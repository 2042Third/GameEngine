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
    python Tools/Soak.py --selftest

Measures, per sample:

- of the process, read by this tool: its private bytes (Windows: the commit charge; Linux: RssAnon), its handle count
  (Windows; Linux: open file descriptors) and, on Windows, its GDI and USER objects;
- with --perf-log <csv> (a file the program writes a row per frame into: StrataRuntime's --perf-log), the last complete
  row's columns named by --columns (by default the frame, the device's memory and its staging, the program's own private
  memory, the resident asset pools, the upload queue and every column whose name starts with "Renderer."). The file is
  only read; the program must be told to write it.

The report (printed, and with --out written as report.json beside samples.csv and the program's output, program.log):

- the program's exit code, how long it ran, the frames of the last row read, and whether its output says the graphics
  device was lost (the engine's "The graphics device was lost", NVRHI's "Device Removed!", Vulkan's DEVICE_LOST);
- per measure: its first value after the warm-up (--warmup, the first part of the run that is left out: loading,
  streaming and caches filling), its minimum, maximum and last value, the medians of the first and the last fifth of the
  samples after the warm-up, their difference (the growth), the growth per 10,000 frames where frames are known, and
  "grows" when the growth exceeds both the measure's absolute threshold (--grow-mb for megabytes, --grow-count for
  counts) and --grow-ratio of the start's median. Counters that advance with every frame by design (the device's frames
  and submissions, upload batches) never grow: they report their advance per frame and the frames left until they pass
  2^32, where a 32-bit copy of them would wrap.

Exit code: 0 when the program exited with 0, the device was not lost and nothing grows; 1 otherwise (also when the
program ran past --timeout and was ended); 2 for usage errors. Only the standard library is used.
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
c_Wrap32 = float(1 << 32)
# What the engine, NVRHI and Vulkan write when the device is lost (VulkanGraphicsDevice::OnDeviceLost, nvrhi::vulkan's
# Queue::submit, vk::Result names), compared without case.
c_DeviceLostMarkers = ['graphics device was lost', 'device removed', 'device_lost', 'devicelost']
# The tail of the perf log read for its last row: rows are well below this.
c_PerfLogTailBytes = 256 * 1024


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


def analyze(samples, warmup, grow_mb, grow_count, grow_ratio):
    """Per measure: where it started and ended after the warm-up, and whether it grows. Samples are dicts of floats with
    'Seconds' and, where known, 'Log.Frame'."""
    kept = [sample for sample in samples if sample['Seconds'] >= warmup]
    names = sorted({name for sample in kept for name in sample if name not in ('Seconds', 'Log.Frame')})
    frames = [sample['Log.Frame'] for sample in kept if 'Log.Frame' in sample]
    measures = {}
    for name in names:
        series = [(sample.get('Log.Frame'), sample[name]) for sample in kept if name in sample]
        values = [value for _, value in series]
        if len(values) < 2:
            continue
        fifth = max(1, len(values) // 5)
        start = statistics.median(values[:fifth])
        end = statistics.median(values[-fifth:])
        growth = end - start
        threshold = grow_mb if is_megabytes(name) else grow_count
        entry = {
            'first': values[0], 'min': min(values), 'max': max(values), 'last': values[-1],
            'startMedian': start, 'endMedian': end, 'growth': growth,
            'grows': growth > threshold and growth > grow_ratio * abs(start),
            'samples': len(values),
        }
        if name in c_AdvancingColumns:
            entry['grows'] = False
            entry['advances'] = True
        first_frame = next((frame for frame, _ in series if frame is not None), None)
        last_frame = next((frame for frame, _ in reversed(series) if frame is not None), None)
        if first_frame is not None and last_frame is not None and last_frame > first_frame:
            entry['growthPer10kFrames'] = (values[-1] - values[0]) * 10000.0 / (last_frame - first_frame)
            if entry.get('advances'):
                per_frame = (values[-1] - values[0]) / (last_frame - first_frame)
                entry['perFrame'] = per_frame
                # Frames from the last sample until the counter passes 2^32 (a 32-bit copy of it would wrap there).
                entry['framesTo32BitWrap'] = (c_Wrap32 - values[-1]) / per_frame if per_frame > 0 and values[-1] < c_Wrap32 else None
        measures[name] = entry
    return {'measures': measures, 'lastFrame': frames[-1] if frames else None,
        'growing': sorted(name for name, entry in measures.items() if entry['grows'])}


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


def format_report(report):
    lines = ['Soak: exit code %s after %.0f s%s%s' % (report['exitCode'], report['seconds'],
        '' if report['lastFrame'] is None else ', %d frames' % report['lastFrame'],
        ' (ended at the timeout)' if report['timedOut'] else '')]
    if report['deviceLost']:
        lines.append('Device lost: %s' % report['deviceLost'])
    lines.append('%-28s %12s %12s %12s %12s %14s  %s' % ('measure', 'start', 'end', 'max', 'growth', 'per 10k frames', ''))
    for name, entry in sorted(report['measures'].items()):
        rate = entry.get('growthPer10kFrames')
        lines.append('%-28s %12.2f %12.2f %12.2f %12.2f %14s  %s' % (name, entry['startMedian'], entry['endMedian'],
            entry['max'], entry['growth'], '' if rate is None else '%.3f' % rate,
            'GROWS' if entry['grows'] else ('advances %.3f a frame' % entry['perFrame'] if 'perFrame' in entry else '')))
    lines.append('Growing: %s' % (', '.join(report['growing']) if report['growing'] else 'nothing'))
    return '\n'.join(lines)


# The run ---------------------------------------------------------------------------------------------------------------

def run(command, out_directory, perf_log, columns, interval, warmup, timeout, grow_mb, grow_count, grow_ratio, quiet=False):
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

    report = analyze(samples, warmup, grow_mb, grow_count, grow_ratio)
    report.update({'command': command, 'exitCode': process.returncode, 'seconds': seconds, 'timedOut': timed_out,
        'deviceLost': find_device_loss(log_path), 'warmupSeconds': warmup})
    if perf_log:
        # The final row, once the program closed the file.
        final = read_last_row(perf_log, ['Frame'])
        if 'Log.Frame' in final:
            report['lastFrame'] = final['Log.Frame']

    names = sorted({name for sample in samples for name in sample})
    with open(os.path.join(out_directory, 'samples.csv'), 'w', newline='', encoding='utf-8') as file:
        writer = csv.writer(file)
        writer.writerow(names)
        for sample in samples:
            writer.writerow(['' if name not in sample else '%.3f' % sample[name] for name in names])
    with open(os.path.join(out_directory, 'report.json'), 'w', encoding='utf-8') as file:
        json.dump(report, file, indent=2)
    return report


def passed(report):
    return (report is not None and report['exitCode'] == 0 and not report['timedOut'] and not report['deviceLost']
        and not report['growing'])


# Self-test -------------------------------------------------------------------------------------------------------------

def fake_program(mode, perf_log):
    """A stand-in for a game: writes a perf log row per tick; 'leak' keeps memory, handles and device memory it takes."""
    kept = []
    files = []
    with open(perf_log, 'w', encoding='utf-8', newline='') as log:
        log.write('Frame,WorkMs,DeviceMB,StagingMB,Renderer.Thing,Renderer.DeviceFrames\n')
        for frame in range(1, 61):
            device = 500.0 + (frame * 10.0 if mode == 'leak' else 0.0)
            log.write('%d,1.0,%.1f,4.0,%d,%d\n' % (frame, device, frame * 10 if mode == 'leak' else 7, frame * 1000))
            log.flush()
            if mode == 'leak':
                kept.append(bytearray(b'\x01') * (4 << 20))  # Written, so that resident memory (Linux) counts it too
                for _ in range(20):
                    files.append(open(perf_log, 'rb'))
            if mode == 'lost' and frame == 30:
                print('[error] Strata: The graphics device was lost (vkQueueSubmit). Rendering stops; restart the application.',
                    flush=True)
            time.sleep(0.05)
    for file in files:
        file.close()
    return 0


def selftest():
    failures = []

    def check(condition, message):
        if not condition:
            failures.append(message)

    with tempfile.TemporaryDirectory(prefix='StrataSoakSelftest') as directory:
        reports = {}
        for mode in ('flat', 'leak', 'lost'):
            out = os.path.join(directory, mode)
            perf_log = os.path.join(directory, mode + '.csv')
            command = [sys.executable, '-I', os.path.abspath(__file__), '--fake-program', mode, perf_log]
            reports[mode] = run(command, out, perf_log, c_DefaultColumns, interval=0.1, warmup=0.5, timeout=120,
                grow_mb=32.0, grow_count=200.0, grow_ratio=0.1, quiet=True)
            check(reports[mode] is not None, '%s: the program did not start' % mode)
            check(os.path.isfile(os.path.join(out, 'report.json')) and os.path.isfile(os.path.join(out, 'samples.csv')),
                '%s: report.json or samples.csv is missing' % mode)
        flat, leak, lost = reports['flat'], reports['leak'], reports['lost']
        if flat and leak and lost:
            check(passed(flat), 'flat: should pass, growing %s, exit %s' % (flat['growing'], flat['exitCode']))
            check(flat['lastFrame'] == 60, 'flat: the last frame is %s, not 60' % flat['lastFrame'])
            check('Log.DeviceMB' in flat['measures'] and 'Log.Renderer.Thing' in flat['measures'],
                'flat: the default and prefixed columns are not sampled: %s' % sorted(flat['measures']))
            check('Log.WorkMs' not in flat['measures'], 'flat: a column not asked for is sampled')
            frames = flat['measures'].get('Log.Renderer.DeviceFrames', {})
            check(frames.get('advances') and not frames.get('grows') and abs(frames.get('perFrame', 0.0) - 1000.0) < 1e-6,
                'flat: an advancing counter is not reported as advancing 1000 a frame: %s' % frames)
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

        # A program that runs past the timeout is ended and fails.
        out = os.path.join(directory, 'timeout')
        sleeper = [sys.executable, '-I', '-c', 'import time; time.sleep(60)']
        ended = run(sleeper, out, None, c_DefaultColumns, interval=0.1, warmup=0.0, timeout=1.0, grow_mb=32.0,
            grow_count=200.0, grow_ratio=0.1, quiet=True)
        check(ended is not None and ended['timedOut'] and not passed(ended), 'timeout: the program was not ended')

        # A truncated last line is not read as a row.
        partial = os.path.join(directory, 'partial.csv')
        with open(partial, 'w', encoding='utf-8', newline='') as file:
            file.write('Frame,DeviceMB\n1,10\n2,1')
        check(read_last_row(partial, ['Frame', 'DeviceMB']) == {'Log.Frame': 1.0, 'Log.DeviceMB': 10.0},
            'partial: the unfinished row was read')
        check(read_last_row(os.path.join(directory, 'missing.csv'), ['Frame']) == {}, 'missing: a missing log gave values')

    for failure in failures:
        print('FAIL: %s' % failure)
    print('Soak self-test: %s' % ('passed' if not failures else '%d failures' % len(failures)))
    return 0 if not failures else 1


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
    parser.add_argument('--timeout', type=float, default=0.0, help='Minutes after which the program is ended (0: never)')
    parser.add_argument('--grow-mb', type=float, default=32.0, help='Growth in MB a megabyte measure must exceed (default 32)')
    parser.add_argument('--grow-count', type=float, default=200.0, help='Growth a count must exceed (default 200)')
    parser.add_argument('--grow-ratio', type=float, default=0.1, help='Growth relative to the start it must exceed (default 0.1)')
    parser.add_argument('--selftest', action='store_true', help='Check the tool against stand-in programs')
    parser.add_argument('command', nargs=argparse.REMAINDER, help='-- <program> [arguments...]')
    arguments = parser.parse_args()
    if arguments.selftest:
        return selftest()
    command = arguments.command[1:] if arguments.command[:1] == ['--'] else arguments.command
    if not command:
        parser.print_usage(sys.stderr)
        print('Soak: name the program to run after --', file=sys.stderr)
        return c_ExitUsage
    if arguments.interval <= 0 or arguments.warmup < 0 or arguments.timeout < 0:
        print('Soak: --interval must be positive, --warmup and --timeout not negative', file=sys.stderr)
        return c_ExitUsage
    out = arguments.out or tempfile.mkdtemp(prefix='StrataSoak')
    columns = [name.strip() for name in arguments.columns.split(',')] if arguments.columns else c_DefaultColumns
    report = run(command, out, arguments.perf_log, columns, arguments.interval, arguments.warmup, arguments.timeout * 60.0,
        arguments.grow_mb, arguments.grow_count, arguments.grow_ratio)
    if report is None:
        return 1
    print(format_report(report))
    print('Soak: report in %s' % out)
    return 0 if passed(report) else 1


if __name__ == '__main__':
    sys.exit(main())
