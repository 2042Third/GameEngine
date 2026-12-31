#!/usr/bin/env python3
"""Runs a game or the editor for a long session and reports what grows: a soak test.

A leak or a counter that wraps shows only after many frames: a game that runs for an hour must keep its memory, handles
and GPU resources flat once it has warmed up. This tool starts a program, samples it every few seconds until it exits, and
reports how every measure moved after the warm-up (Docs/DeveloperGuide.md, "Soak runs"):

    python Tools/Soak.py --out soak -- build/windows/bin/Release/StrataRuntime.exe --game Game.stgame \\
        --resolution 1280x720 --frames 200000 --perf-log soak/perf.csv
    python Tools/Soak.py --out soak --perf-log soak/perf.csv -- <the same command>   # also the runtime's own columns
    python Tools/Soak.py --out soak -- build/windows/bin/Release/StrataEditor.exe --project Copy --window-size 1280x720 \\
        --layout soak/layout.ini --frames 200000
    python Tools/Soak.py --reanalyze soak --warmup-frames 150000   # judges a stored run again (samples.csv, report.json)
    python Tools/Soak.py --selftest

Measures, per sample:

- of the process, read by this tool: its private bytes (Windows: the commit charge; Linux: RssAnon), its handle count
  (Windows; Linux: open file descriptors) and, on Windows, its GDI and USER objects;
- with --perf-log <csv> (a file the program writes a row per frame into: StrataRuntime's --perf-log), the last complete
  row's columns named by --columns (by default the frame, the device's memory and its staging, the program's own private
  memory, the resident asset pools, the upload queue and every column whose name starts with "Renderer."). The file is
  only read; the program must be told to write it.

The analysis leaves out the warm-up (--warmup seconds, or --warmup-frames frames of the perf log: loading, streaming and
caches filling) and judges every measure by its kind:

- counters that advance by design (the device's frames and submissions, the renderer's frame number, upload batches,
  staging buffers created) never grow: they report their advance per frame and the frames left until they pass 2^32,
  where a 32-bit copy of them would wrap;
- held counts (frames in flight, pooled queries, deferred releases, bindless and timestamp slots, swapchains) grow when
  the median of the last fifth of the samples is above the largest value of the first fifth by more than --grow-held: one
  slot or query kept every few thousand frames shows; the process's handles, GDI and USER objects likewise by more than
  --grow-handles (files open and close while assets stream, and threads come and go);
- every other measure (megabytes, other counts) grows when the least-squares slope over all samples after the warm-up
  exceeds --grow-mb-per-hour (--grow-count-per-hour) for an hour of play at 60 frames a second (by the perf log's frames;
  without them, per hour of the clock) and the fitted line rises by more than --grow-mb (--grow-count) across those
  samples: a slow leak shows in a long enough run whatever the size of the process, while the noise of a short run and
  a streaming tour's swings, which the fit averages, do not. The medians of the first and last fifth of the samples are
  reported beside it.

A run measured nothing, and fails, when fewer than --min-samples samples remain after the warm-up, or when --perf-log was
given and no row of it was ever read.

Exit code: 0 when the program exited with 0, the device was not lost, the run measured something and nothing grows; 1
otherwise (also when the program ran past --timeout and was ended); 2 for usage errors. Only the standard library is
used.
"""

import argparse
import csv
import json
import os
import statistics
import subprocess
import sys
import tempfile
import time

if os.name == 'nt':
    import ctypes
    from ctypes import wintypes

c_ExitUsage = 2
c_DefaultColumns = ['Frame', 'DeviceMB', 'StagingMB', 'PrivateMB', 'ResidentGpuTexturesMB', 'ResidentGpuBuffersMB',
    'ResidentCpuMB', 'UploadQueueMB']
c_ColumnPrefixes = ['Renderer.']
# Columns that count what happened so far and advance with every frame by design (frames, submissions, upload batches):
# never "grows", but reported with their advance per frame and how many frames it takes them to pass 2^32 at that rate.
c_AdvancingColumns = ['Log.Renderer.DeviceFrames', 'Log.Renderer.FrameNumber', 'Log.Renderer.CompletedSubmissions',
    'Log.Renderer.UploadBatches', 'Log.Renderer.StagingBuffersCreated']
# Counts of what is held right now, which stay small and flat in a healthy session: judged by --grow-held.
c_HeldColumns = ['Log.Renderer.FramesInFlight', 'Log.Renderer.PooledFrameQueries', 'Log.Renderer.DeferredReleases',
    'Log.Renderer.BindlessSlots', 'Log.Renderer.BindlessCapacity', 'Log.Renderer.TimestampSlots',
    'Log.Renderer.SwapchainCreations']
# The process's held objects, which move by a few while assets stream: judged by --grow-handles.
c_ProcessHeldColumns = ['Process.Handles', 'Process.GDIObjects', 'Process.USERObjects']
c_Wrap32 = float(1 << 32)
# An hour of play at 60 frames a second, the unit slopes are judged in when the perf log gives frames.
c_FramesPerHour = 60.0 * 3600.0
# What the engine, NVRHI and Vulkan write when the device is lost (VulkanGraphicsDevice::OnDeviceLost, nvrhi::vulkan's
# Queue::submit, vk::Result names), compared without case.
c_DeviceLostMarkers = ['graphics device was lost', 'device removed', 'device_lost', 'devicelost']
# The tail of the perf log read for its last row: rows are well below this.
c_PerfLogTailBytes = 256 * 1024


class Rules:
    """How the analysis judges a run (the command line's warm-up and thresholds)."""

    def __init__(self, warmup=60.0, warmup_frames=0.0, grow_mb=32.0, grow_count=200.0, grow_held=2.0, grow_handles=16.0,
            grow_mb_per_hour=64.0, grow_count_per_hour=200.0, min_samples=10):
        self.warmup = warmup
        self.warmup_frames = warmup_frames
        self.grow_mb = grow_mb
        self.grow_count = grow_count
        self.grow_held = grow_held
        self.grow_handles = grow_handles
        self.grow_mb_per_hour = grow_mb_per_hour
        self.grow_count_per_hour = grow_count_per_hour
        self.min_samples = min_samples

    def describe(self):
        warmup = ('the first %g frames' % self.warmup_frames) if self.warmup_frames > 0 else ('the first %g s' % self.warmup)
        return ('warm-up %s; grows: a held count above the start by more than %g (process handles: %g), another measure '
            'by more than %g MB (%g) an hour and %g MB (%g) across the run') % (warmup, self.grow_held, self.grow_handles,
            self.grow_mb_per_hour, self.grow_count_per_hour, self.grow_mb, self.grow_count)

# Process measures ------------------------------------------------------------------------------------------------------

if os.name == 'nt':
    class ProcessMemoryCounters(ctypes.Structure):
        _fields_ = [('cb', wintypes.DWORD), ('PageFaultCount', wintypes.DWORD), ('PeakWorkingSetSize', ctypes.c_size_t),
            ('WorkingSetSize', ctypes.c_size_t), ('QuotaPeakPagedPoolUsage', ctypes.c_size_t),
            ('QuotaPagedPoolUsage', ctypes.c_size_t), ('QuotaPeakNonPagedPoolUsage', ctypes.c_size_t),
            ('QuotaNonPagedPoolUsage', ctypes.c_size_t), ('PagefileUsage', ctypes.c_size_t),
            ('PeakPagefileUsage', ctypes.c_size_t), ('PrivateUsage', ctypes.c_size_t)]

    c_Kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)
    c_User32 = ctypes.WinDLL('user32', use_last_error=True)
    c_Kernel32.OpenProcess.restype = wintypes.HANDLE
    c_Kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    c_Kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    c_Kernel32.GetProcessHandleCount.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
    c_Kernel32.K32GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(ProcessMemoryCounters), wintypes.DWORD]
    c_User32.GetGuiResources.restype = wintypes.DWORD
    c_User32.GetGuiResources.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    c_ProcessQueryLimitedInformation = 0x1000
    c_ProcessVmRead = 0x0010
    c_GdiObjects = 0
    c_UserObjects = 1


class ProcessProbe:
    """Reads a running process's memory and handles. Values the system does not report are left out."""

    def __init__(self, pid):
        self.pid = pid
        self.handle = None
        if os.name == 'nt':
            self.handle = c_Kernel32.OpenProcess(c_ProcessQueryLimitedInformation | c_ProcessVmRead, False, pid)

    def close(self):
        if self.handle:
            c_Kernel32.CloseHandle(self.handle)
            self.handle = None

    def sample(self):
        values = {}
        if os.name == 'nt':
            if not self.handle:
                return values
            counters = ProcessMemoryCounters()
            counters.cb = ctypes.sizeof(counters)
            if c_Kernel32.K32GetProcessMemoryInfo(self.handle, ctypes.byref(counters), counters.cb):
                values['Process.PrivateMB'] = counters.PrivateUsage / (1 << 20)
            count = wintypes.DWORD(0)
            if c_Kernel32.GetProcessHandleCount(self.handle, ctypes.byref(count)):
                values['Process.Handles'] = float(count.value)
            values['Process.GDIObjects'] = float(c_User32.GetGuiResources(self.handle, c_GdiObjects))
            values['Process.USERObjects'] = float(c_User32.GetGuiResources(self.handle, c_UserObjects))
            return values
        try:
            with open('/proc/%d/status' % self.pid, encoding='utf-8') as status:
                for line in status:
                    if line.startswith('RssAnon:'):
                        values['Process.PrivateMB'] = int(line.split()[1]) / 1024.0
            values['Process.Handles'] = float(len(os.listdir('/proc/%d/fd' % self.pid)))
        except (OSError, ValueError, IndexError):
            pass  # Not Linux (macOS reports neither without extra tools), or the process just ended
        return values


# The program's perf log ------------------------------------------------------------------------------------------------

def read_last_row(path, wanted):
    """The named columns of the last complete row of a CSV the program is writing, as floats; {} while it has none."""
    try:
        with open(path, 'rb') as file:
            header = file.readline().decode('utf-8', 'replace').rstrip('\r\n')
            file.seek(0, os.SEEK_END)
            size = file.tell()
            start = max(len(header) + 1, size - c_PerfLogTailBytes)
            file.seek(start)
            tail = file.read(size - start).decode('utf-8', 'replace')
    except OSError:
        return {}
    columns = next(csv.reader([header]), []) if header else []
    # The last line is complete only when it ends with a newline (the program may be writing it).
    lines = tail.split('\n')
    complete = [line.rstrip('\r') for line in lines[:-1] if line.strip()]
    if not complete or not columns:
        return {}
    fields = next(csv.reader([complete[-1]]), [])
    if len(fields) != len(columns):
        return {}
    values = {}
    for index, name in enumerate(columns):
        if name in wanted or any(name.startswith(prefix) for prefix in c_ColumnPrefixes):
            try:
                values['Log.' + name] = float(fields[index])
            except ValueError:
                pass  # An empty field: nothing reported this frame
    return values


# Analysis --------------------------------------------------------------------------------------------------------------

def is_megabytes(name):
    return name.endswith('MB')


def fit_slope(points):
    """The least-squares slope of (x, y) points, or None when x does not vary."""
    count = len(points)
    mean_x = sum(x for x, _ in points) / count
    mean_y = sum(y for _, y in points) / count
    spread = sum((x - mean_x) ** 2 for x, _ in points)
    if spread <= 0.0:
        return None
    return sum((x - mean_x) * (y - mean_y) for x, y in points) / spread


def keep_after_warmup(samples, rules):
    if rules.warmup_frames > 0:
        return [sample for sample in samples if sample.get('Log.Frame', -1.0) >= rules.warmup_frames]
    return [sample for sample in samples if sample['Seconds'] >= rules.warmup]


def analyze(samples, rules):
    """Per measure: where it started and ended after the warm-up, its slope, and whether it grows (the module's
    docstring). Samples are dicts of floats with 'Seconds' and, where known, 'Log.Frame'."""
    kept = keep_after_warmup(samples, rules)
    names = sorted({name for sample in kept for name in sample if name not in ('Seconds', 'Log.Frame')})
    frames = [sample['Log.Frame'] for sample in samples if 'Log.Frame' in sample]
    by_frames = bool(kept) and all('Log.Frame' in sample for sample in kept)
    measures = {}
    for name in names:
        series = [sample for sample in kept if name in sample]
        values = [sample[name] for sample in series]
        if len(values) < 2:
            continue
        fifth = max(1, len(values) // 5)
        start = statistics.median(values[:fifth])
        end = statistics.median(values[-fifth:])
        growth = end - start
        entry = {
            'first': values[0], 'min': min(values), 'max': max(values), 'last': values[-1],
            'startMedian': start, 'endMedian': end, 'growth': growth, 'samples': len(values), 'grows': False,
        }
        # The slope over every sample after the warm-up, per hour of play at 60 frames a second (or of the clock), and
        # how far the fitted line rises across them.
        points = [(sample['Log.Frame'] if by_frames else sample['Seconds'], sample[name]) for sample in series]
        slope = fit_slope(points)
        if slope is not None:
            entry['perHour'] = slope * (c_FramesPerHour if by_frames else 3600.0)
            entry['fitRise'] = slope * (points[-1][0] - points[0][0])
            if by_frames:
                entry['growthPer10kFrames'] = slope * 10000.0
        if name in c_AdvancingColumns:
            entry['advances'] = True
            first_frame, last_frame = series[0].get('Log.Frame'), series[-1].get('Log.Frame')
            if first_frame is not None and last_frame is not None and last_frame > first_frame:
                per_frame = (values[-1] - values[0]) / (last_frame - first_frame)
                entry['perFrame'] = per_frame
                # Frames from the last sample until the counter passes 2^32 (a 32-bit copy of it would wrap there).
                entry['framesTo32BitWrap'] = (c_Wrap32 - values[-1]) / per_frame if per_frame > 0 and values[-1] < c_Wrap32 else None
        elif name in c_HeldColumns or name in c_ProcessHeldColumns:
            if end > max(values[:fifth]) + (rules.grow_held if name in c_HeldColumns else rules.grow_handles):
                entry['grows'], entry['rule'] = True, 'held'
        else:
            megabytes = is_megabytes(name)
            threshold = rules.grow_mb if megabytes else rules.grow_count
            per_hour_threshold = rules.grow_mb_per_hour if megabytes else rules.grow_count_per_hour
            if entry.get('perHour', 0.0) > per_hour_threshold and entry.get('fitRise', 0.0) > threshold:
                entry['grows'], entry['rule'] = True, 'slope'
        measures[name] = entry
    return {'measures': measures, 'lastFrame': frames[-1] if frames else None, 'keptSamples': len(kept),
        'slopeUnit': 'an hour of play at 60 frames a second' if by_frames else 'an hour of the clock',
        'rules': rules.describe(), 'growing': sorted(name for name, entry in measures.items() if entry['grows'])}


def find_device_loss(log_path):
    """The first line of the program's output that reports a lost device, or None."""
    try:
        with open(log_path, encoding='utf-8', errors='replace') as log:
            for line in log:
                lowered = line.lower()
                if any(marker in lowered for marker in c_DeviceLostMarkers):
                    return line.strip()
    except OSError:
        pass
    return None


def failures(report, rules, perf_log):
    """Why the run fails (empty when it passes)."""
    reasons = []
    if report['exitCode'] != 0:
        reasons.append('the program exited with %s' % report['exitCode'])
    if report['timedOut']:
        reasons.append('the program ran past the timeout and was ended')
    if report['deviceLost']:
        reasons.append('the device was lost')
    if report['keptSamples'] < rules.min_samples:
        reasons.append('measured nothing: %d samples after the warm-up, %d needed' % (report['keptSamples'], rules.min_samples))
    if perf_log and not any(name.startswith('Log.') for name in report['measures']):
        reasons.append('measured nothing of the perf log: %s was never read after the warm-up' % perf_log)
    if report['growing']:
        reasons.append('growing: %s' % ', '.join(report['growing']))
    return reasons


def format_report(report):
    lines = ['Soak: exit code %s after %.0f s%s%s' % (report['exitCode'], report['seconds'],
        '' if report['lastFrame'] is None else ', %d frames' % report['lastFrame'],
        ' (ended at the timeout)' if report['timedOut'] else '')]
    if report['deviceLost']:
        lines.append('Device lost: %s' % report['deviceLost'])
    lines.append('Rules: %s; %d samples after the warm-up; slopes per %s' % (report['rules'], report['keptSamples'],
        report['slopeUnit']))
    lines.append('%-34s %12s %12s %12s %12s %12s  %s' % ('measure', 'start', 'end', 'max', 'growth', 'per hour', ''))
    for name, entry in sorted(report['measures'].items()):
        rate = entry.get('perHour')
        if entry['grows']:
            verdict = 'GROWS (%s)' % entry['rule']
        elif 'perFrame' in entry:
            verdict = 'advances %.3f a frame' % entry['perFrame']
        else:
            verdict = ''
        lines.append('%-34s %12.2f %12.2f %12.2f %12.2f %12s  %s' % (name, entry['startMedian'], entry['endMedian'],
            entry['max'], entry['growth'], '' if rate is None else '%.2f' % rate, verdict))
    lines.append('Growing: %s' % (', '.join(report['growing']) if report['growing'] else 'nothing'))
    lines.append('Verdict: %s' % ('passed' if not report['failures'] else 'failed (%s)' % '; '.join(report['failures'])))
    return '\n'.join(lines)


def judge(report, samples, rules, perf_log):
    """Fills the report's analysis and verdict from the samples."""
    last_frame = report.get('lastFrame')
    report.update(analyze(samples, rules))
    if last_frame is not None and (report['lastFrame'] is None or last_frame > report['lastFrame']):
        report['lastFrame'] = last_frame
    report['warmupSeconds'] = rules.warmup
    report['warmupFrames'] = rules.warmup_frames
    report['failures'] = failures(report, rules, perf_log)
    return report


def passed(report):
    return report is not None and not report['failures']


# The run ---------------------------------------------------------------------------------------------------------------

def run(command, out_directory, perf_log, columns, interval, timeout, rules, quiet=False):
    os.makedirs(out_directory, exist_ok=True)
    log_path = os.path.join(out_directory, 'program.log')
    samples = []
    started = time.monotonic()
    timed_out = False
    with open(log_path, 'wb') as log:
        try:
            process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        except OSError as error:
            print('Soak: cannot start %s: %s' % (command[0], error), file=sys.stderr)
            return None
        probe = ProcessProbe(process.pid)
        try:
            next_report = started + 60.0
            while True:
                try:
                    process.wait(timeout=interval)
                    break
                except subprocess.TimeoutExpired:
                    pass
                now = time.monotonic()
                sample = {'Seconds': now - started}
                sample.update(probe.sample())
                if perf_log:
                    sample.update(read_last_row(perf_log, columns))
                samples.append(sample)
                if not quiet and now >= next_report:
                    next_report = now + 60.0
                    print('Soak: %.0f s, frame %s, private %.1f MB, handles %s' % (sample['Seconds'],
                        int(sample['Log.Frame']) if 'Log.Frame' in sample else '?', sample.get('Process.PrivateMB', 0.0),
                        int(sample['Process.Handles']) if 'Process.Handles' in sample else '?'), flush=True)
                if timeout and now - started > timeout:
                    timed_out = True
                    process.kill()
                    process.wait()
                    break
        finally:
            probe.close()
            if process.poll() is None:
                process.kill()
                process.wait()
    seconds = time.monotonic() - started

    report = {'command': command, 'exitCode': process.returncode, 'seconds': seconds, 'timedOut': timed_out,
        'deviceLost': find_device_loss(log_path), 'lastFrame': None, 'perfLog': perf_log}
    if perf_log:
        # The final row, once the program closed the file.
        final = read_last_row(perf_log, ['Frame'])
        if 'Log.Frame' in final:
            report['lastFrame'] = final['Log.Frame']
    judge(report, samples, rules, perf_log)

    write_samples(os.path.join(out_directory, 'samples.csv'), samples)
    with open(os.path.join(out_directory, 'report.json'), 'w', encoding='utf-8') as file:
        json.dump(report, file, indent=2)
    return report


def write_samples(path, samples):
    names = sorted({name for sample in samples for name in sample})
    with open(path, 'w', newline='', encoding='utf-8') as file:
        writer = csv.writer(file)
        writer.writerow(names)
        for sample in samples:
            writer.writerow(['' if name not in sample else '%.3f' % sample[name] for name in names])


def read_samples(path):
    samples = []
    with open(path, newline='', encoding='utf-8') as file:
        for row in csv.DictReader(file):
            samples.append({name: float(value) for name, value in row.items() if value not in ('', None)})
    return samples


def reanalyze(directory, rules):
    """Judges a stored run (its samples.csv and report.json) again with the given rules; None when they cannot be read."""
    try:
        samples = read_samples(os.path.join(directory, 'samples.csv'))
        with open(os.path.join(directory, 'report.json'), encoding='utf-8') as file:
            stored = json.load(file)
        report = {key: stored[key] for key in ('command', 'exitCode', 'seconds', 'timedOut', 'deviceLost')}
    except (OSError, ValueError, KeyError) as error:
        print('Soak: cannot read the run in %s: %s' % (directory, error), file=sys.stderr)
        return None
    report['lastFrame'] = stored.get('lastFrame')
    perf_log = stored.get('perfLog')
    return judge(report, samples, rules, perf_log)


# Self-test -------------------------------------------------------------------------------------------------------------

def fake_program(mode, perf_log):
    """A stand-in for a game: writes a perf log row per tick; 'leak' keeps memory, handles and device memory it takes
    until it ends, 'lost' reports a lost device, 'fail' exits with 1 and 'short' ends after two frames."""
    kept = []
    files = []
    frames = 2 if mode == 'short' else 60
    with open(perf_log, 'w', encoding='utf-8', newline='') as log:
        log.write('Frame,WorkMs,DeviceMB,StagingMB,Renderer.Thing,Renderer.DeviceFrames,Renderer.StagingBuffersCreated,'
            'Renderer.FramesInFlight\n')
        for frame in range(1, frames + 1):
            device = 500.0 + (frame * 10.0 if mode == 'leak' else 0.0)
            log.write('%d,1.0,%.1f,4.0,%d,%d,%d,%d\n' % (frame, device, frame * 10 if mode == 'leak' else 7, frame * 1000,
                frame // 7, 1 + frame % 2))
            log.flush()
            if mode == 'leak':
                kept.append(bytearray(b'\x01') * (4 << 20))  # Written, so that resident memory (Linux) counts it too
                # Two descriptors a frame, 120 in all: within the lowest default open-file limit (macOS: 256).
                for _ in range(2):
                    files.append(open(perf_log, 'rb'))
            if mode == 'lost' and frame == 30:
                print('[critical] Strata: The graphics device was lost (vkQueueSubmit) after 30 frames. Rendering stops; '
                    'restart the application.', flush=True)
            time.sleep(0.05)
    if mode == 'leak':
        # A program that leaks holds everything until the system takes it back. Letting go here instead showed in the last
        # samples of a busy machine, where a program takes long to end (the pause: always), as handles that do not grow.
        time.sleep(0.5)
        os._exit(0)
    return 1 if mode == 'fail' else 0


def synthetic_samples(count, frames_per_sample, measure):
    """Samples of a run at one per second whose perf log advances frames_per_sample frames between them, with
    measure(index) giving each sample's other values."""
    samples = []
    for index in range(count):
        sample = {'Seconds': float(index), 'Log.Frame': float(index * frames_per_sample)}
        sample.update(measure(index))
        samples.append(sample)
    return samples


def selftest():
    failed = []

    def check(condition, message):
        if not condition:
            failed.append(message)

    rules = Rules(warmup=0.2, min_samples=10)
    with tempfile.TemporaryDirectory(prefix='StrataSoakSelftest') as directory:
        reports = {}
        for mode in ('flat', 'leak', 'lost', 'fail', 'short'):
            out = os.path.join(directory, mode)
            perf_log = os.path.join(directory, mode + '.csv')
            command = [sys.executable, '-I', os.path.abspath(__file__), '--fake-program', mode, perf_log]
            reports[mode] = run(command, out, perf_log, c_DefaultColumns, interval=0.1, timeout=120, rules=rules, quiet=True)
            check(reports[mode] is not None, '%s: the program did not start' % mode)
            check(os.path.isfile(os.path.join(out, 'report.json')) and os.path.isfile(os.path.join(out, 'samples.csv')),
                '%s: report.json or samples.csv is missing' % mode)
            if reports[mode] is not None:
                check('Verdict:' in format_report(reports[mode]), '%s: the report does not format' % mode)
        # The same stand-in, but the perf log the tool is told to read is not the one the program writes.
        out = os.path.join(directory, 'unread')
        command = [sys.executable, '-I', os.path.abspath(__file__), '--fake-program', 'flat', os.path.join(directory, 'written.csv')]
        unread = run(command, out, os.path.join(directory, 'elsewhere.csv'), c_DefaultColumns, interval=0.1, timeout=120,
            rules=rules, quiet=True)

        flat, leak, lost, fail, short = (reports[mode] for mode in ('flat', 'leak', 'lost', 'fail', 'short'))
        if flat and leak and lost and fail and short and unread:
            check(passed(flat), 'flat: should pass: %s' % flat['failures'])
            check(flat['lastFrame'] == 60, 'flat: the last frame is %s, not 60' % flat['lastFrame'])
            check('Log.DeviceMB' in flat['measures'] and 'Log.Renderer.Thing' in flat['measures'],
                'flat: the default and prefixed columns are not sampled: %s' % sorted(flat['measures']))
            check('Log.WorkMs' not in flat['measures'], 'flat: a column not asked for is sampled')
            for name, per_frame in (('Log.Renderer.DeviceFrames', 1000.0), ('Log.Renderer.StagingBuffersCreated', 1.0 / 7.0)):
                entry = flat['measures'].get(name, {})
                check(entry.get('advances') and not entry.get('grows') and abs(entry.get('perFrame', 0.0) - per_frame) < 0.05,
                    'flat: %s is not reported as advancing %.3f a frame: %s' % (name, per_frame, entry))
            check(not flat['measures'].get('Log.Renderer.FramesInFlight', {}).get('grows', True),
                'flat: a held count that alternates between 1 and 2 grows')
            check(not passed(leak), 'leak: should fail')
            for name in ('Log.DeviceMB', 'Log.Renderer.Thing'):
                check(name in leak['growing'], 'leak: %s is not reported growing (%s)' % (name, leak['growing']))
            if os.name == 'nt' or sys.platform.startswith('linux'):
                for name in ('Process.PrivateMB', 'Process.Handles'):
                    check(name in leak['growing'], 'leak: %s is not reported growing (%s)' % (name, leak['growing']))
            rate = leak['measures'].get('Log.DeviceMB', {}).get('growthPer10kFrames')
            check(rate is not None and abs(rate - 100000.0) < 1.0, 'leak: DeviceMB per 10k frames is %s, not 100000' % rate)
            check(not passed(lost) and lost['deviceLost'] and 'device was lost' in lost['deviceLost'],
                'lost: the device loss is not reported (%s)' % lost['deviceLost'])
            check(not lost['growing'], 'lost: reports growth %s' % lost['growing'])
            check(not passed(fail) and any('exited with 1' in reason for reason in fail['failures']),
                'fail: an exit code of 1 passes: %s' % fail['failures'])
            check(not passed(short) and any('measured nothing' in reason for reason in short['failures']),
                'short: a run that ended in its warm-up passes: %s' % short['failures'])
            check(not passed(unread) and any('never read' in reason for reason in unread['failures']),
                'unread: a perf log never read passes: %s' % unread['failures'])

            # A stored run judged again gives the same verdict, and a stricter warm-up by frames keeps fewer samples.
            again = reanalyze(os.path.join(directory, 'flat'), rules)
            check(again is not None and passed(again) and again['keptSamples'] == flat['keptSamples'],
                'reanalyze: the flat run is judged differently: %s' % (again and again['failures']))
            later = reanalyze(os.path.join(directory, 'flat'), Rules(warmup_frames=30, min_samples=1))
            check(later is not None and 0 < later['keptSamples'] < flat['keptSamples'],
                'reanalyze: --warmup-frames 30 keeps %s samples of %d' % (later and later['keptSamples'], flat['keptSamples']))

        # A program that runs past the timeout is ended and fails.
        out = os.path.join(directory, 'timeout')
        sleeper = [sys.executable, '-I', '-c', 'import time; time.sleep(60)']
        ended = run(sleeper, out, None, c_DefaultColumns, interval=0.1, timeout=1.0, rules=Rules(warmup=0.0, min_samples=1),
            quiet=True)
        check(ended is not None and ended['timedOut'] and not passed(ended), 'timeout: the program was not ended')

        # A truncated last line is not read as a row.
        partial = os.path.join(directory, 'partial.csv')
        with open(partial, 'w', encoding='utf-8', newline='') as file:
            file.write('Frame,DeviceMB\n1,10\n2,1')
        check(read_last_row(partial, ['Frame', 'DeviceMB']) == {'Log.Frame': 1.0, 'Log.DeviceMB': 10.0},
            'partial: the unfinished row was read')
        check(read_last_row(os.path.join(directory, 'missing.csv'), ['Frame']) == {}, 'missing: a missing log gave values')

    # Judged without a program: 200 samples, 1,500 frames apart (300,000 frames).
    analysis_rules = Rules(warmup=0.0)
    # A slow leak in a large process: 1 GB plus 0.2 KB a frame (60 MB over the run, 43 MB an hour of play), found at a
    # threshold of 32 MB an hour whatever the start; at 0.1 KB a frame (30 MB over the run, 21.6 an hour) it passes.
    slow = analyze(synthetic_samples(200, 1500, lambda index: {'Log.PrivateMB': 1000.0 + index * 1500 * 0.0002 +
        (5.0 if index % 2 else -5.0)}), Rules(warmup=0.0, grow_mb_per_hour=32.0))
    entry = slow['measures']['Log.PrivateMB']
    check(entry['grows'] and entry.get('rule') == 'slope' and abs(entry['perHour'] - 43.2) < 1.0,
        'slow: a slow leak under a large start is not found by its slope: %s' % entry)
    slower = analyze(synthetic_samples(200, 1500, lambda index: {'Log.PrivateMB': 1000.0 + index * 1500 * 0.0001}),
        Rules(warmup=0.0, grow_mb_per_hour=32.0))
    check(not slower['growing'], 'slow: 21.6 MB an hour grows at a threshold of 32: %s' % slower['growing'])
    # A held count that keeps one more every 1,500 frames (200 more by the end) grows; one that wobbles by one, or handles
    # that wobble by eight, do not.
    held = analyze(synthetic_samples(200, 1500, lambda index: {'Log.Renderer.PooledFrameQueries': 2.0 + index,
        'Log.Renderer.DeferredReleases': float(index % 2), 'Process.Handles': 665.0 + index % 9}), analysis_rules)
    check(held['growing'] == ['Log.Renderer.PooledFrameQueries'], 'held: %s grow, not the pooled queries alone' % held['growing'])
    # A held count that steps up by three once, late in the run, grows too.
    step = analyze(synthetic_samples(200, 1500, lambda index: {'Log.Renderer.BindlessSlots': 81.0 + (3.0 if index > 150 else 0.0)}),
        analysis_rules)
    check(step['growing'] == ['Log.Renderer.BindlessSlots'], 'held: a late step of 3 slots does not grow: %s' % step['growing'])
    # Handles that leak one every 7,500 frames (40 by the end) grow.
    handles = analyze(synthetic_samples(200, 1500, lambda index: {'Process.Handles': 665.0 + index // 5}), analysis_rules)
    check(handles['growing'] == ['Process.Handles'], 'held: 40 leaked handles do not grow: %s' % handles['growing'])
    # A tour's streaming swings device memory by 200 MB every 50 samples: no leak.
    cycle = analyze(synthetic_samples(200, 1500, lambda index: {'Log.DeviceMB': 900.0 + (100.0 if (index // 25) % 2 else -100.0)}),
        analysis_rules)
    check(not cycle['growing'], 'cycle: a streaming cycle grows: %s' % cycle['growing'])

    for failure in failed:
        print('FAIL: %s' % failure)
    print('Soak self-test: %s' % ('passed' if not failed else '%d failures' % len(failed)))
    return 0 if not failed else 1


def main():
    if len(sys.argv) == 4 and sys.argv[1] == '--fake-program':
        return fake_program(sys.argv[2], sys.argv[3])
    parser = argparse.ArgumentParser(description='Runs a program for a long session and reports what grows.')
    parser.add_argument('--out', help='Directory for report.json, samples.csv and program.log (default: a new temporary one)')
    parser.add_argument('--perf-log', help='A CSV the program writes a row per frame into (StrataRuntime --perf-log), read')
    parser.add_argument('--columns', help='Comma-separated perf log columns to sample (default: %s, and Renderer.*)'
        % ','.join(c_DefaultColumns))
    parser.add_argument('--interval', type=float, default=5.0, help='Seconds between samples (default 5)')
    parser.add_argument('--warmup', type=float, default=60.0, help='Seconds left out of the analysis at the start (default 60)')
    parser.add_argument('--warmup-frames', type=float, default=0.0,
        help='Frames of the perf log left out of the analysis instead of --warmup (default 0: use --warmup)')
    parser.add_argument('--timeout', type=float, default=0.0, help='Minutes after which the program is ended (0: never)')
    parser.add_argument('--grow-mb', type=float, default=32.0,
        help='Rise in MB across the run a megabyte measure\'s fitted line must exceed to grow (default 32)')
    parser.add_argument('--grow-count', type=float, default=200.0,
        help='Rise across the run a count\'s fitted line must exceed to grow (default 200)')
    parser.add_argument('--grow-held', type=float, default=2.0,
        help='How far a held count may end above the start\'s largest value (default 2)')
    parser.add_argument('--grow-handles', type=float, default=16.0,
        help='How far the process\'s handles, GDI or USER objects may end above the start\'s largest value (default 16)')
    parser.add_argument('--grow-mb-per-hour', type=float, default=64.0,
        help='Slope in MB an hour of play a megabyte measure must not exceed (default 64)')
    parser.add_argument('--grow-count-per-hour', type=float, default=200.0,
        help='Slope an hour of play a count must not exceed (default 200)')
    parser.add_argument('--min-samples', type=int, default=10, help='Samples needed after the warm-up (default 10)')
    parser.add_argument('--reanalyze', metavar='DIR', help='Judge the run stored in DIR (samples.csv, report.json) again')
    parser.add_argument('--selftest', action='store_true', help='Check the tool against stand-in programs')
    parser.add_argument('command', nargs=argparse.REMAINDER, help='-- <program> [arguments...]')
    arguments = parser.parse_args()
    if arguments.selftest:
        return selftest()
    if (arguments.interval <= 0 or arguments.warmup < 0 or arguments.warmup_frames < 0 or arguments.timeout < 0
            or arguments.min_samples < 1):
        print('Soak: --interval must be positive, --min-samples at least 1, --warmup, --warmup-frames and --timeout not '
            'negative', file=sys.stderr)
        return c_ExitUsage
    rules = Rules(arguments.warmup, arguments.warmup_frames, arguments.grow_mb, arguments.grow_count, arguments.grow_held,
        arguments.grow_handles, arguments.grow_mb_per_hour, arguments.grow_count_per_hour, arguments.min_samples)
    if arguments.reanalyze:
        report = reanalyze(arguments.reanalyze, rules)
        if report is None:
            return 1
        print(format_report(report))
        return 0 if passed(report) else 1
    command = arguments.command[1:] if arguments.command[:1] == ['--'] else arguments.command
    if not command:
        parser.print_usage(sys.stderr)
        print('Soak: name the program to run after --', file=sys.stderr)
        return c_ExitUsage
    out = arguments.out or tempfile.mkdtemp(prefix='StrataSoak')
    columns = [name.strip() for name in arguments.columns.split(',')] if arguments.columns else c_DefaultColumns
    report = run(command, out, arguments.perf_log, columns, arguments.interval, arguments.timeout * 60.0, rules)
    if report is None:
        return 1
    print(format_report(report))
    print('Soak: report in %s' % out)
    return 0 if passed(report) else 1


if __name__ == '__main__':
    sys.exit(main())
