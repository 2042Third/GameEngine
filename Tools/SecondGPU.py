#!/usr/bin/env python3
"""Runs the GPU suites on a second driver and compares what fails with a list: CI's job on Mesa's software driver.

The engine is developed on one vendor's card. The CI job "Second GPU driver" (.github/workflows/ci.yml) runs the GPU
suites of StrataTests on lavapipe, Mesa's Vulkan driver for the CPU, so that a pass which only works on that card shows
before a player finds it (Docs/DeveloperGuide.md, "The second GPU driver"). Any other machine can run it too:

    python3 Tools/SecondGPU.py device                                         # what the Vulkan loader's first device is
    python3 Tools/SecondGPU.py run --tests build/linux/bin/Release/StrataTests --out results
    python3 Tools/SecondGPU.py run --tests <StrataTests> --out results --suite 'GPU.SceneRenderer.SSR'
    python3 Tools/SecondGPU.py interrupted --out results      # what a run that was killed had found
    python3 Tools/SecondGPU.py names --tests <StrataTests>    # does the list name only cases there are? (no device)
    python3 Tools/SecondGPU.py trace --tests <StrataTests>    # does the tool read what StrataTests prints? (no device)
    python3 Tools/SecondGPU.py --selftest

device prints the driver, its version and whether it has what the renderer's optional passes ask for (ray queries, clip
distances), from vulkaninfo; it fails without a device, and when the driver is not the one the list was written for.

run asks StrataTests for its cases and runs every suite of the list (StrataTests/SecondGPU.json) in a process of its own,
--jobs at a time. A case that crashes or outlasts --case-seconds costs that case: the suite goes on after it in a new
process. The list says which suites run, which are left out and why, and which cases are known to fail on that driver and
why. The run fails (exit code 1) when

- a case fails that is not a known failure,
- a known failure passes: its entry is removed, so that the list stays what the driver really does,
- an unsteady case crashes or hangs (one whose outcome follows how fast the machine is: it may pass or fail),
- the list names a suite or a case that no longer exists,
- another case runs than the one whose turn it is (doctest's filters match more loosely than names),
- --minutes ran out before every suite ran.

A case that cannot run on the device says so with MESSAGE("skipped: <what the device lacks>") and is counted as skipped.
The errors the engine logged most, the validation layer's among them, are listed as the reason behind many failures.
<out>/report.json holds every case with its seconds, <out>/<suite>.log what the suite printed. On GitHub the results are
also annotations, which can be read without the job's log (Tools/CIStatus.py annotations <commit> --all). Only the
standard library is used.

On Linux the report also says how much memory each case's process held at most, and how little the machine had left at
the worst moment, with the cases that ran then: a software driver's textures are the machine's own memory. When less than
c_SpareMegabytes are left, the case whose process holds the most is ended and runs again after all others, alone; one that
takes the machine's memory alone too has failed. Without that the kernel ends some program, and a hosted runner with it.

A run that is told to stop (SIGTERM, SIGINT) ends its suites and reports what it had found, which suites had finished and
which cases were running. report.json is written anew every few seconds meanwhile, so that a run that was killed without
a word leaves the same: interrupted prints that, and nothing after a run that reported itself.
"""

import argparse
import concurrent.futures
import fnmatch
import json
import os
import queue
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import xml.etree.ElementTree

c_ExitUsage = 2
c_DefaultList = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'StrataTests', 'SecondGPU.json')
c_TraceVariable = 'STRATA_TEST_TRACE'
# What StrataTests prints per case with STRATA_TEST_TRACE=results (StrataTests/src/TestCrashReporter.cpp).
c_TraceLine = re.compile(r'^\[(test case|passed|failed|failure|skipped)\] (.*)$')
c_MaxTracedNameBytes = 511  # It cuts a case's name there
# Has StrataTests run its cases marked doctest::skip() too: the ones the command trace runs.
c_NoSkip = '--no-skip=true'
# How long a program may take to its first case: starting it and making the device are not the case's time.
c_StartSeconds = 300.0
# An error the engine logged, the validation layer's among them (the console pattern of Strata/Core/Log.cpp).
c_ErrorLine = re.compile(r'\[(?:error|critical)\] \S+: (.*)$')
# What differs between two reports of one error: handles, addresses and numbers.
c_ErrorVariable = re.compile(r'0x[0-9a-fA-F]+|\d+(?:\.\d+)?')
c_MaxLoggedErrors = 12
c_MaxErrorCharacters = 900
c_SourcePrefix = re.compile(r'^\S*?[/\\](?=StrataTests[/\\]src[/\\])')
c_MaxFailuresPerCase = 4
c_MaxFailureCharacters = 600
c_CrashTailLines = 12
c_SlowestCount = 12
c_LargestCount = 12
# How often a waiting suite looks whether the run was told to stop, and how often the watch samples and writes.
c_PollSeconds = 0.5
c_WatchSeconds = 1.0
# What the machine keeps free: about what the suites, side by side, take between two looks at the memory.
c_SpareMegabytes = 2048
# GitHub keeps 4096 bytes of an annotation's message and 10 annotations of a kind per step.
c_MaxAnnotationBytes = 3900
c_MaxAnnotations = 9

c_Separator = ' / '


class ListError(Exception):
    pass


def case_key(suite, name):
    return suite + c_Separator + name


def load_list(path):
    """The list: {'Driver', 'Suites', 'Excluded': [(suites, cases, reason)], 'KnownFailures': {case: reason},
    'Unsteady': {case: reason}}."""
    try:
        with open(path, encoding='utf-8') as file:
            document = json.load(file)
    except (OSError, ValueError) as error:
        raise ListError('%s cannot be read: %s' % (path, error))
    if not isinstance(document, dict):
        raise ListError('%s is not a JSON object' % path)
    unknown = set(document) - {'_comment', 'Driver', 'Suites', 'Excluded', 'KnownFailures', 'Unsteady'}
    if unknown:
        raise ListError('%s has unknown members: %s' % (path, ', '.join(sorted(unknown))))

    def texts(value, what):
        if not isinstance(value, list) or not all(isinstance(entry, str) and entry for entry in value):
            raise ListError('%s: %s is not a list of names' % (path, what))
        return value

    def groups(name, members):
        entries = document.get(name, [])
        if not isinstance(entries, list):
            raise ListError('%s: %s is not a list' % (path, name))
        for entry in entries:
            if not isinstance(entry, dict) or not isinstance(entry.get('Reason'), str) or not entry['Reason'].strip():
                raise ListError('%s: an entry of %s has no Reason' % (path, name))
            if set(entry) - {'Reason'} - set(members) or not any(member in entry for member in members):
                raise ListError('%s: an entry of %s must hold a Reason and %s' % (path, name, ' or '.join(members)))
        return entries

    excluded = []
    for entry in groups('Excluded', ('Suites', 'Cases')):
        excluded.append((texts(entry.get('Suites', []), 'Suites of Excluded'), texts(entry.get('Cases', []), 'Cases of Excluded'),
                         entry['Reason']))
    named = {'KnownFailures': {}, 'Unsteady': {}}
    for member, cases in named.items():
        for entry in groups(member, ('Cases',)):
            for case in texts(entry['Cases'], 'Cases of ' + member):
                if any(case in others for others in named.values()):
                    raise ListError('%s: %s names "%s", which is named already' % (path, member, case))
                cases[case] = entry['Reason']
    suites = texts(document.get('Suites'), 'Suites')
    if not suites:
        raise ListError('%s: Suites is empty' % path)
    driver = document.get('Driver', '')
    if not isinstance(driver, str):
        raise ListError('%s: Driver is not a name' % path)
    return {'Driver': driver, 'Suites': suites, 'Excluded': excluded, **named}


def matches(name, pattern):
    return fnmatch.fnmatchcase(name.lower(), pattern.lower())


def escape_filter(text):
    """A name as a doctest filter: commas separate filters unless escaped."""
    return text.replace('\\', '\\\\').replace(',', '\\,')


def list_cases(tests, suites):
    """Every case of the suites as (suite, name), in the order doctest runs them."""
    command = tests + ['--test-suite=' + ','.join(suites), '--list-test-cases', '--reporters=xml', '--no-intro=true']
    result = subprocess.run(command, capture_output=True, stdin=subprocess.DEVNULL, timeout=600, cwd=os.path.dirname(tests[0]) or None)
    text = result.stdout.decode('utf-8', errors='replace')
    start = text.find('<?xml')
    end = text.rfind('</doctest>')
    if start < 0 or end < 0:
        raise ListError('the test program did not list its cases (exit code %d): %s' % (result.returncode, text[-500:]))
    try:
        root = xml.etree.ElementTree.fromstring(text[start:end + len('</doctest>')])
    except xml.etree.ElementTree.ParseError as error:
        raise ListError('the test program\'s list of cases is not XML: %s' % error)
    # doctest lists the cases marked doctest::skip() whether or not it is asked to run them.
    return [(case.get('testsuite', ''), case.get('name', '')) for case in root.iter('TestCase')
            if case.get('skipped') != 'true' or c_NoSkip in tests]


class Plan:
    """What a run does: the suites in order with the cases of each, the cases left out, and what the list names wrongly."""

    def __init__(self, cases, tests, only):
        self.suites = {}
        self.excluded_cases = {}
        self.excluded_count = 0
        self.stale = []
        keys = {case_key(suite, name) for suite, name in cases}
        names = {suite for suite, _ in cases}
        for patterns, excluded_cases, _ in tests['Excluded']:
            self.stale += ['Excluded: no suite matches "%s"' % pattern for pattern in patterns
                           if not any(matches(suite, pattern) for suite in names)]
            self.stale += ['Excluded: there is no case "%s"' % case for case in excluded_cases if case not in keys]
        for member in ('KnownFailures', 'Unsteady'):
            self.stale += ['%s: there is no case "%s"' % (member, case) for case in tests[member] if case not in keys]
        self.stale += ['Suites: no suite matches "%s"' % pattern for pattern in tests['Suites']
                       if not any(matches(suite, pattern) for suite in names)]
        for suite, name in cases:
            if only and not any(matches(suite, pattern) for pattern in only):
                continue
            if any(matches(suite, pattern) for patterns, _, _ in tests['Excluded'] for pattern in patterns):
                self.excluded_count += 1
                continue
            if any(case_key(suite, name) in excluded_cases for _, excluded_cases, _ in tests['Excluded']):
                self.excluded_cases.setdefault(suite, []).append(name)
                self.excluded_count += 1
                continue
            self.suites.setdefault(suite, []).append(name)
        for patterns, excluded_cases, _ in tests['Excluded']:
            for member in ('KnownFailures', 'Unsteady'):
                for case in tests[member]:
                    suite = case.split(c_Separator, 1)[0]
                    if case in excluded_cases or any(matches(suite, pattern) for pattern in patterns):
                        self.stale.append('%s: "%s" is also excluded' % (member, case))


def traced_name(suite, name):
    """How StrataTests' trace names a case."""
    return case_key(suite, name).encode('utf-8')[:c_MaxTracedNameBytes].decode('utf-8', errors='replace')


def read_kilobytes(path):
    """The sizes in a file of /proc (meminfo, a process's status) as {name: kB}; empty where there is none."""
    try:
        with open(path, encoding='utf-8', errors='replace') as file:
            return {match.group(1): int(match.group(2)) for match in re.finditer(r'^(\w+):\s*(\d+) kB$', file.read(), re.MULTILINE)}
    except OSError:
        return {}


def read_machine():
    """The machine's memory in MB; nothing where /proc does not tell."""
    machine = read_kilobytes('/proc/meminfo')
    if 'MemAvailable' not in machine:
        return {}
    return {'total': machine.get('MemTotal', 0) // 1024, 'available': machine['MemAvailable'] // 1024,
            'swapUsed': (machine.get('SwapTotal', 0) - machine.get('SwapFree', 0)) // 1024}


def reset_peak(process):
    """Has the kernel count a process's peak of memory (VmHWM) anew from here on. Where it cannot, the peak is that of
    the process so far."""
    try:
        with open('/proc/%d/clear_refs' % process.pid, 'w', encoding='utf-8') as file:
            file.write('5')
    except OSError:
        pass


class Ending:
    """Tells a run to stop, from a signal handler or another thread."""

    def __init__(self):
        self.reason = ''
        self.event = threading.Event()

    def end(self, reason):
        self.reason = self.reason or reason
        self.event.set()


def end_process(process):
    """Ends the process and, where the system groups them, what it started."""
    if process.poll() is not None:
        return
    try:
        if os.name == 'posix':
            os.killpg(process.pid, signal.SIGKILL)
        else:
            process.kill()
    except OSError:
        process.kill()
    process.wait()


class SuiteRun:
    """Runs one suite's cases, a new process after every one that ends the program."""

    def __init__(self, tests, suite, cases, excluded, directory, case_seconds, deadline, ending):
        self.tests = tests
        self.suite = suite
        self.cases = cases
        self.excluded = excluded
        self.log = os.path.join(directory, re.sub(r'[^A-Za-z0-9._-]', '_', suite) + '.log')
        self.case_seconds = case_seconds
        self.deadline = deadline
        self.ending = ending
        self.results = [{'suite': suite, 'case': name, 'result': 'not run', 'seconds': 0.0, 'megabytes': 0, 'failures': [],
                         'skipped': '', 'ended': False, 'postponed': ''}
                        for name in cases]
        self.problems = []
        self.errors = {}
        self.lock = threading.Lock()  # Of errors, which the watch reads while the suite runs
        self.current = None  # (process, result, start) of the case that runs
        self.finished = False
        self.short = None  # The result of the case to end for the memory it holds, and what the report says of it
        self.postponed = []  # The indices of the cases that were ended for that and run again, alone
        self.alone = False

    def run(self):
        with open(self.log, 'wb') as log:
            first = 0
            while first < len(self.cases) and time.monotonic() < self.deadline and not self.ending.reason:
                first = self.run_from(first, len(self.cases), log)
        self.finished = all(result['result'] not in ('not run', 'running') for result in self.results)
        return self

    def run_postponed(self):
        """Runs the cases again that were ended for the memory they held, each in a process of its own."""
        self.alone = True
        with open(self.log, 'ab') as log:
            for index in self.postponed:
                if time.monotonic() < self.deadline and not self.ending.reason:
                    self.run_from(index, index + 1, log)
        self.finished = all(result['result'] not in ('not run', 'running') for result in self.results)
        return self

    def measure(self):
        """Notes the memory that the running case's process held at most since the case began."""
        current = self.current
        if current:
            process, result, _ = current
            result['megabytes'] = max(result['megabytes'], read_kilobytes('/proc/%d/status' % process.pid).get('VmHWM', 0) // 1024)

    def run_from(self, first, last, log):
        """Runs the cases from the index first up to last, in one process. Returns the index to go on with."""
        command = self.tests + ['--test-suite=' + self.suite, '--first=%d' % (first + 1), '--last=%d' % last,
                                '--no-intro=true', '--no-breaks=true']
        if self.excluded:
            command.append('--test-case-exclude=' + ','.join(escape_filter(name) for name in self.excluded))
        environment = dict(os.environ)
        environment[c_TraceVariable] = 'results'
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=subprocess.DEVNULL,
                                   env=environment, cwd=os.path.dirname(self.tests[0]) or None,
                                   start_new_session=os.name == 'posix')
        lines = queue.Queue()
        lock = self.lock
        tail = []

        def read(stream, trace):
            for raw in stream:
                error = c_ErrorLine.search(raw.decode('utf-8', errors='replace').rstrip())
                with lock:
                    log.write(raw)
                    if error:
                        entry = self.errors.setdefault(c_ErrorVariable.sub('#', error.group(1)), [0, error.group(1)])
                        entry[0] += 1
                    if not raw.startswith(b'[test case] '):
                        tail.append(raw.decode('utf-8', errors='replace').rstrip())
                        del tail[:-c_CrashTailLines]
                if trace:
                    lines.put(raw.decode('utf-8', errors='replace').rstrip('\r\n'))
            if trace:
                lines.put(None)

        readers = [threading.Thread(target=read, args=(process.stdout, False), daemon=True),
                   threading.Thread(target=read, args=(process.stderr, True), daemon=True)]
        for reader in readers:
            reader.start()

        index = first - 1  # The case that runs, or ran last
        running = False
        started = time.monotonic()
        allowed = max(c_StartSeconds, self.case_seconds)
        ended = ''
        while True:
            if self.ending.reason:
                ended = 'time'
                break
            if running and self.short and self.short[0] is self.results[index]:
                ended = 'memory'
                break
            limit = min(started + allowed, self.deadline)
            try:
                line = lines.get(timeout=min(c_PollSeconds, max(0.0, limit - time.monotonic())))
            except queue.Empty:
                if time.monotonic() < limit:
                    continue
                ended = 'time' if time.monotonic() >= self.deadline else 'case'
                break
            if line is None:
                break
            match = c_TraceLine.match(line)
            if not match:
                continue
            event, text = match.groups()
            if event == 'test case':
                if not text.startswith(self.suite + c_Separator):
                    continue
                expected = traced_name(self.suite, self.cases[index + 1]) if index + 1 < last else 'the end'
                if text != expected:
                    self.problems.append('%s: "%s" ran where "%s" was expected: no result after it can be told apart' % (self.suite, text, expected))
                    ended = 'order'
                    break
                index += 1
                running = True
                started = time.monotonic()
                allowed = self.case_seconds
                self.results[index]['result'] = 'running'
                reset_peak(process)
                self.current = (process, self.results[index], started)
            elif running:
                result = self.results[index]
                if event == 'failure':
                    if len(result['failures']) < c_MaxFailuresPerCase:
                        result['failures'].append(c_SourcePrefix.sub('', text)[:c_MaxFailureCharacters])
                elif event == 'skipped':
                    result['skipped'] = text
                else:
                    self.measure()
                    self.current = None
                    result['result'] = 'skipped' if event == 'passed' and result['skipped'] else event
                    result['seconds'] = float(text)
                    running = False
                    started = time.monotonic()
        if ended:
            self.measure()
            end_process(process)
        else:
            try:
                process.wait(timeout=60)
            except subprocess.TimeoutExpired:
                end_process(process)
        self.current = None
        for reader in readers:
            reader.join(timeout=10)
        if process.returncode in (-signal.SIGTERM, -signal.SIGINT):
            # Whoever tells the run to stop often tells its processes too, and theirs may arrive first.
            self.ending.event.wait(c_PollSeconds)
        if ended in ('time', 'order') or self.ending.reason:
            if running:
                self.results[index]['seconds'] = time.monotonic() - started
            return last
        if ended == 'memory' and not self.alone:
            result = self.results[index]
            result.update({'result': 'not run', 'postponed': self.short[1], 'failures': [], 'skipped': ''})
            self.short = None
            self.postponed.append(index)
            return index + 1
        with lock:
            last_lines = ' | '.join(line for line in tail if line)
        if running:
            result = self.results[index]
            result['result'] = 'failed'
            result['ended'] = True
            result['seconds'] = time.monotonic() - started
            result['failures'].append('ran longer than %d s and was ended' % self.case_seconds if ended == 'case'
                                      else 'was ended, though it ran alone: ' + self.short[1] if ended == 'memory'
                                      else 'ended the program (exit code %s): %s' % (process.returncode, last_lines[-c_MaxFailureCharacters:]))
            return index + 1
        if index + 1 < last:
            # No case ran when the program ended: a new process would end the same way when this one ran none at all.
            what = 'the program ended' if not ended else 'the program was ended after %d s' % allowed
            self.problems.append('%s: %s between two cases (exit code %s): %s'
                                 % (self.suite, what, process.returncode, last_lines[-c_MaxFailureCharacters:]))
            return index + 1 if index >= first else last
        failed = any(result['result'] == 'failed' for result in self.results[first:last])
        if process.returncode != (1 if failed else 0):
            self.problems.append('%s: the program ended with exit code %s after its last case: %s'
                                 % (self.suite, process.returncode, last_lines[-c_MaxFailureCharacters:]))
        return last


def judge(plan, tests, runs):
    """What the results mean against the list, also of a run that still goes on."""
    known, unsteady = tests['KnownFailures'], tests['Unsteady']
    results = [result for run in runs for result in run.results]
    report = {'counts': {}, 'excluded': plan.excluded_count, 'new': [], 'known': [], 'unsteady': [], 'fixed': [], 'notRun': [], 'running': [],
              'skipped': [], 'postponed': ['%s: %s' % (case_key(result['suite'], result['case']), result['postponed'])
                                           for result in results if result['postponed']],
              'problems': list(plan.stale), 'finished': [suite_line(run, tests) for run in runs if run.finished],
              'results': results}
    errors = {}
    for run in runs:
        report['problems'] += run.problems
        with run.lock:
            logged = [(key, count, text) for key, (count, text) in run.errors.items()]
        for key, count, text in logged:
            entry = errors.setdefault(key, [0, text, run.suite])
            entry[0] += count
    # Tests log errors on purpose too: what is logged most comes first, and none of it fails the run by itself.
    report['errors'] = ['%d times, first in %s: %s' % (count, suite, text[:c_MaxErrorCharacters])
                        for count, text, suite in sorted(errors.values(), key=lambda entry: -entry[0])[:c_MaxLoggedErrors]]
    # Two cases of a suite may have one name: a known failure passes when every case of its name does.
    failing = {case_key(result['suite'], result['case']) for result in results if result['result'] == 'failed'}
    passing = {case_key(result['suite'], result['case']) for result in results if result['result'] in ('passed', 'skipped')}
    for result in results:
        key = case_key(result['suite'], result['case'])
        report['counts'][result['result']] = report['counts'].get(result['result'], 0) + 1
        if result['result'] == 'failed':
            report['known' if key in known else 'unsteady' if key in unsteady and not result['ended'] else 'new'].append(result)
        elif result['result'] == 'not run':
            report['notRun'].append(key)
        elif result['result'] == 'running':
            report['running'].append(key)
        elif result['result'] == 'skipped':
            report['skipped'].append('%s: %s' % (key, result['skipped']))
    report['unsteadyRan'] = len([result for result in results if case_key(result['suite'], result['case']) in unsteady
                                 and result['result'] not in ('not run', 'running')])
    report['fixed'] = sorted(key for key in known if key in passing and key not in failing)
    report['passed'] = bool(results) and not (report['new'] or report['fixed'] or report['notRun'] or report['running'] or report['problems'])
    seconds = {run.suite: sum(result['seconds'] for result in run.results) for run in runs}
    report['slowest'] = ['%s %.0f s' % entry for entry in sorted(seconds.items(), key=lambda entry: -entry[1])[:c_SlowestCount]]
    return report


def suite_line(run, tests):
    counts = {}
    for result in run.results:
        kind = result['result']
        key = case_key(result['suite'], result['case'])
        if kind == 'failed' and key in tests['KnownFailures']:
            kind = 'known to fail'
        elif kind == 'failed' and key in tests['Unsteady'] and not result['ended']:
            kind = 'unsteady'
        counts[kind] = counts.get(kind, 0) + 1
    return '%s: %s in %.0f s' % (run.suite, ', '.join('%d %s' % (count, kind) for kind, count in sorted(counts.items())),
                                 sum(result['seconds'] for result in run.results))


class Watch:
    """While a run goes on: samples the memory of the running cases and of the machine, has the largest case ended when the
    machine runs short, and keeps report.json at what the run has found so far, for whoever finds it after the run was
    killed."""

    def __init__(self, plan, tests_list, runs, directory, began, machine):
        self.plan = plan
        self.tests_list = tests_list
        self.runs = runs
        self.path = os.path.join(directory, 'report.json')
        self.began = began
        self.machine = machine
        self.shortened = None  # (run, current) of the case that was told to end for its memory: until it has, no other is
        self.memory = {}
        self.over = threading.Event()
        self.thread = threading.Thread(target=self.watch, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *_):
        self.over.set()
        self.thread.join()

    def watch(self):
        written = float('-inf')
        while True:
            self.sample()
            if time.monotonic() - written >= c_WatchSeconds:
                try:
                    self.write(self.report(complete=False))
                except OSError:
                    pass  # The next one is due soon: Windows replaces no file that somebody reads, and a full disk may get room
                written = time.monotonic()
            if self.over.wait(c_PollSeconds):
                return

    def sample(self):
        for run in self.runs:
            run.measure()
        machine = self.machine()
        if not machine:
            return
        available = machine['available']
        if not self.memory or available < self.memory['leastAvailable']:
            self.memory = {'total': machine['total'], 'leastAvailable': available, 'swapUsed': machine['swapUsed'],
                           'atMinute': (time.monotonic() - self.began) / 60.0, 'running': self.running()}
        if self.shortened:
            run, told = self.shortened
            if run.current is told:
                return
            self.shortened = None
        if available >= c_SpareMegabytes:
            return
        held = [(read_kilobytes('/proc/%d/status' % current[0].pid).get('VmRSS', 0) // 1024, run, current)
                for run, current in [(run, run.current) for run in self.runs] if current]
        if held:
            megabytes, run, current = max(held, key=lambda entry: entry[0])
            run.short = (current[1], 'its process held %d MB when the machine had %d MB left' % (megabytes, available))
            self.shortened = (run, current)

    def running(self):
        lines = []
        for current in [run.current for run in self.runs]:
            if current:
                process, result, started = current
                held = read_kilobytes('/proc/%d/status' % process.pid).get('VmRSS', 0) // 1024
                lines.append('%s (%.0f s%s)' % (case_key(result['suite'], result['case']), time.monotonic() - started, ', %d MB' % held if held else ''))
        return lines

    def report(self, complete, problems=()):
        report = judge(self.plan, self.tests_list, self.runs)
        if problems:
            report['problems'] = list(problems) + report['problems']
            report['passed'] = False
        report['complete'] = complete
        report['minutes'] = (time.monotonic() - self.began) / 60.0
        report['memory'] = self.memory
        largest = sorted((result for result in report['results'] if result['megabytes']), key=lambda result: -result['megabytes'])
        report['largest'] = ['%s %d MB' % (case_key(result['suite'], result['case']), result['megabytes']) for result in largest[:c_LargestCount]]
        return report

    def write(self, report):
        # Whoever reads it never finds half of one.
        with open(self.path + '.new', 'w', encoding='utf-8', newline='\n') as file:
            json.dump(report, file, indent='\t')
            file.write('\n')
        os.replace(self.path + '.new', self.path)


def run_list(tests, tests_list, directory, only=None, jobs=2, case_seconds=300.0, minutes=0.0, quiet=False, ending=None,
             machine=read_machine):
    os.makedirs(directory, exist_ok=True)
    ending = ending or Ending()
    began = time.monotonic()
    deadline = began + minutes * 60.0 if minutes > 0 else float('inf')
    plan = Plan(list_cases(tests, tests_list['Suites']), tests_list, only)
    runs = [SuiteRun(tests, suite, cases, plan.excluded_cases.get(suite, []), directory, case_seconds, deadline, ending)
            for suite, cases in plan.suites.items()]
    # The suites with the most cases first: a long one started last would run alone at the end.
    runs.sort(key=lambda run: -len(run.cases))
    with Watch(plan, tests_list, runs, directory, began, machine) as watch:
        with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as executor:
            for done, future in enumerate(concurrent.futures.as_completed([executor.submit(run.run) for run in runs]), 1):
                line = suite_line(future.result(), tests_list)
                if not quiet:
                    print('[%d/%d] %s' % (done, len(runs), line), flush=True)
        for run in runs:
            if run.postponed:
                line = suite_line(run.run_postponed(), tests_list)
                if not quiet:
                    print('[%d alone] %s' % (len(run.postponed), line), flush=True)
    report = watch.report(complete=True, problems=['the run was ended from outside by %s after %.1f minutes'
                                                   % (ending.reason, (time.monotonic() - began) / 60.0)] if ending.reason else ())
    watch.write(report)
    return report


def describe_failure(result):
    return '%s%s%s' % (case_key(result['suite'], result['case']), ''.join('\n    ' + failure for failure in result['failures']),
                       '\n    (%.0f s)' % result['seconds'])


def summarize(report):
    counts = report['counts']
    return '%s: %d passed, %d failed (%d of them known, %d unsteady), %d skipped, %d not run, %d excluded in %.0f minutes\nslowest: %s' % (
        'passed' if report['passed'] else 'FAILED', counts.get('passed', 0), counts.get('failed', 0), len(report['known']),
        len(report['unsteady']), counts.get('skipped', 0), counts.get('not run', 0) + counts.get('running', 0), report['excluded'],
        report['minutes'], ', '.join(report['slowest']))


def describe_memory(report):
    memory = report['memory']
    if not memory:
        return []
    return ['at the least %d of the machine\'s %d MB were available, with %d MB swapped out, after %.1f minutes, when these ran:\n%s'
            % (memory['leastAvailable'], memory['total'], memory['swapUsed'], memory['atMinute'], '\n'.join('    ' + case for case in memory['running'])),
            'the cases whose process held the most:\n%s' % '\n'.join('    ' + case for case in report['largest'])]


def describe_not_run(report):
    """The cases that did not run by their suites: one line for a suite of which none did."""
    suites = {}
    for result in report['results']:
        suites.setdefault(result['suite'], []).append(result['result'] == 'not run')
    missing = set(report['notRun'])
    lines = []
    for suite, cases in suites.items():
        if all(cases):
            lines.append('%s: all of its %d' % (suite, len(cases)))
        else:
            lines += [key for key in missing if key.startswith(suite + c_Separator)]
    return sorted(lines)


def cut(text, limit):
    """Text in pieces of at most `limit` UTF-8 bytes, cut at line ends where a line fits."""
    pieces = ['']
    for line in text.split('\n'):
        line = line.encode('utf-8')[:limit].decode('utf-8', errors='ignore')
        joined = pieces[-1] + '\n' + line if pieces[-1] else line
        if len(joined.encode('utf-8')) > limit:
            pieces.append(line)
        else:
            pieces[-1] = joined
    return pieces


def annotate(kind, title, text):
    pieces = cut(text, c_MaxAnnotationBytes)
    for number, piece in enumerate(pieces, 1):
        name = title if len(pieces) == 1 else '%s (%d of %d)' % (title, number, len(pieces))
        escaped = piece.replace('%', '%25').replace('\r', '%0D').replace('\n', '%0A')
        yield '::%s title=%s::%s' % (kind, name.replace('%', '%25').replace(':', '%3A').replace(',', '%2C'), escaped)


def print_report(report, tests):
    print(summarize(report))
    sections = [('error', 'Problems', report['problems']),
                ('error', 'Cases that were running when the run ended', report['running']),
                ('error', 'Known failures that pass now (remove them from the list)', report['fixed']),
                ('error', 'New failures', [describe_failure(result) for result in report['new']]),
                ('error', 'Cases that did not run in time', describe_not_run(report)),
                # A run that got to its end names what is missing instead.
                ('notice', 'Suites that had finished', report['finished'] if report['running'] or report['notRun'] else []),
                ('notice', 'Ended for the memory they held, to run again alone after the others', report['postponed']),
                ('notice', 'Memory', describe_memory(report)),
                ('notice', 'Skipped', report['skipped']),
                ('notice', 'Errors logged most', report['errors'])]
    for title, results, reason_of in (('Known failures', report['known'], tests['KnownFailures']),
                                      ('Unsteady cases that failed, of %d' % report['unsteadyRan'], report['unsteady'], tests['Unsteady'])):
        reasons = {}
        for result in results:
            key = case_key(result['suite'], result['case'])
            reasons.setdefault(reason_of[key], []).append(key)
        sections.append(('notice', title, ['%s\n%s' % (reason, '\n'.join('    ' + case for case in cases))
                                           for reason, cases in reasons.items()]))
    for _, title, entries in sections:
        if entries:
            print('%s (%d):' % (title, len(entries)))
            for entry in entries:
                print('  ' + entry)
    if os.environ.get('GITHUB_ACTIONS') != 'true':
        return
    annotations = {'error': [], 'notice': list(annotate('notice', 'Second GPU driver', summarize(report)))}
    for kind, title, entries in sections:
        if entries:
            annotations[kind] += annotate(kind, title, '\n'.join(entries))
    for lines in annotations.values():
        for line in lines[:c_MaxAnnotations]:
            print(line)


def show_interrupted(directory, tests_list):
    """Prints what a run that was killed had found, from the report it kept. A run that got to its end printed its own."""
    path = os.path.join(directory, 'report.json')
    try:
        with open(path, encoding='utf-8') as file:
            report = json.load(file)
    except (OSError, ValueError) as error:
        print('SecondGPU: no run left a report: %s' % error)
        return
    if report['complete']:
        print('SecondGPU: the run got to its end and printed its results itself')
        return
    report['problems'].insert(0, 'the run was killed from outside; its last word is from %.1f minutes after its start' % report['minutes'])
    report['passed'] = False
    print_report(report, tests_list)


def parse_device(text):
    """The first device of vulkaninfo's text: driver, versions and the features the optional passes ask for."""

    def value(name):
        match = re.search(r'^\s*%s\s*=\s*(.+?)\s*$' % re.escape(name), text, re.MULTILINE)
        return match.group(1) if match else ''

    def has(feature, *extensions):
        return value(feature) == 'true' and all(re.search(r'^\s*%s\s*:' % extension, text, re.MULTILINE) for extension in extensions)

    if not value('deviceName'):
        return None
    return {
        'device': value('deviceName'),
        'driver': value('driverName'),
        'driverInfo': value('driverInfo'),
        'vulkan': value('apiVersion'),
        'rayQueries': has('rayQuery', 'VK_KHR_ray_query') and has('accelerationStructure', 'VK_KHR_acceleration_structure'),
        'clipDistances': value('maxClipDistances') if has('shaderClipDistance') else '0',
    }


def describe_device(device):
    return '%s, driver %s (%s), Vulkan %s, ray queries: %s, clip distances: %s' % (
        device['device'], device['driver'], device['driverInfo'], device['vulkan'], 'yes' if device['rayQueries'] else 'no',
        device['clipDistances'] if device['clipDistances'] != '0' else 'no')


def show_device(driver):
    if not shutil.which('vulkaninfo'):
        print('SecondGPU: vulkaninfo is not installed (package vulkan-tools)', file=sys.stderr)
        return 1
    result = subprocess.run(['vulkaninfo'], capture_output=True, timeout=120)
    device = parse_device(result.stdout.decode('utf-8', errors='replace'))
    if not device:
        output = (result.stdout + result.stderr).decode('utf-8', errors='replace')
        print('SecondGPU: vulkaninfo names no device (exit code %d): %s' % (result.returncode, output[-1000:]), file=sys.stderr)
        return 1
    text = describe_device(device)
    print(text)
    if os.environ.get('GITHUB_ACTIONS') == 'true':
        print('\n'.join(annotate('notice', 'Second GPU driver: device', text)))
    if driver and driver.lower() != device['driver'].lower():
        print('SecondGPU: the list is written for the driver "%s", not "%s"' % (driver, device['driver']), file=sys.stderr)
        return 1
    return 0


c_FakeCases = [
    ('GPU.Good', 'draws'), ('GPU.Good', 'reads, back\\slash'), ('GPU.Good', 'traces rays'),
    ('GPU.Bad', 'fails as known'), ('GPU.Bad', 'fails anew'), ('GPU.Bad', 'was known and passes'),
    ('GPU.Crash', 'before'), ('GPU.Crash', 'crashes'), ('GPU.Crash', 'after'), ('GPU.Hang', 'hangs'), ('GPU.Hang', 'after the hang'),
    ('GPU.Exit', 'passes'), ('GPU.Window', 'needs a display'), ('GPU.Slow', 'left out, too slow'), ('GPU.Slow', 'quick'),
    ('GPU.Memory', 'holds much'), ('GPU.Memory', 'holds little'),
]
c_FakeMegabytes = 200
c_FakeCommand = [sys.executable, '-I', os.path.abspath(__file__), '--fake-tests']


def fake_tests(arguments):
    """Stands in for StrataTests in the self-test: doctest's filters, list and ranges, and the trace of its cases."""

    def option(name):
        values = [argument.split('=', 1)[1] for argument in arguments if argument.startswith('--%s=' % name)]
        return [part.replace('\\,', ',').replace('\\\\', '\\') for part in re.split(r'(?<!\\),', values[-1])] if values else []

    suites = option('test-suite')
    excluded = option('test-case-exclude') if '--fake-ignores-exclusion' not in arguments else []
    cases = [(suite, name) for suite, name in c_FakeCases if any(matches(suite, pattern) for pattern in suites) and name not in excluded]
    if '--list-test-cases' in arguments:
        root = xml.etree.ElementTree.Element('doctest')
        for suite, name in cases:
            xml.etree.ElementTree.SubElement(root, 'TestCase', name=name, testsuite=suite, skipped='false')
        print('a warning before the list\n<?xml version="1.0" encoding="UTF-8"?>\n' + xml.etree.ElementTree.tostring(root, encoding='unicode'))
        return 0
    if os.environ.get(c_TraceVariable) != 'results':
        return 3

    def trace(event, text):
        print('[%s] %s' % (event, text), file=sys.stderr, flush=True)

    failed = False
    for suite, name in cases[int(option('first')[0]) - 1:int(option('last')[0])]:
        trace('test case', case_key(suite, name))
        if name == 'crashes':
            print('the last words', flush=True)
            os._exit(139)
        if name == 'hangs':
            # Ends early once nobody reads it any more: the self-test kills the tool that started this.
            for _ in range(240):
                time.sleep(0.5)
                print('waits', flush=True)
        if name == 'holds much':
            held = bytearray(b'x' * (c_FakeMegabytes << 20))
            time.sleep(5.0)  # Long enough for the watch to see it, also on a busy machine
            del held
        if name == 'traces rays':
            trace('skipped', 'no ray tracing')
        if name.startswith('fails'):
            print('[12:00:00] [error] STRATA: Vulkan: image 0x12ab is %d wide' % len(name), flush=True)
            trace('failure', '/somewhere/StrataTests/src/Test.cpp:12: a == b is 1 == 2; logged: frame := 3')
            failed = True
        trace('failed' if name.startswith('fails') else 'passed', '0.25')
    if suites == ['GPU.Exit']:
        return 7
    return 1 if failed else 0


c_FakeDevice = '''GPU0:
VkPhysicalDeviceProperties:
	apiVersion        = 1.4.305 (4210993)
	deviceName        = llvmpipe (LLVM 20.1.2, 256 bits)
	maxClipDistances                      = 8
VkPhysicalDeviceVulkan12Properties:
	driverName                                           = llvmpipe
	driverInfo                                           = Mesa 25.0.7
Device Extensions: count = 2
	VK_KHR_acceleration_structure          : extension revision 13
	VK_KHR_ray_query                       : extension revision  1
VkPhysicalDeviceFeatures:
	shaderClipDistance                      = true
	accelerationStructure                                 = true
	rayQuery = true
'''


def check_names(tests, tests_list):
    """Whether everything the list names is among the test program's cases. Needs no device."""
    plan = Plan(list_cases(tests, tests_list['Suites']), tests_list, None)
    for problem in plan.stale:
        print('SecondGPU: %s (rename it in the list, or remove it)' % problem, file=sys.stderr)
    print('SecondGPU: %d cases run on the second driver, %d are excluded, %d names of the list are stale'
          % (sum(len(cases) for cases in plan.suites.values()), plan.excluded_count, len(plan.stale)))
    return 0 if not plan.stale else 1


# The cases of StrataTests/src/Testing/SecondGPUTraceCases.cpp, which only check_trace runs: what is read of each, as the
# result and texts that its failures hold.
c_TraceSuite = 'Testing.SecondGPUTrace'
c_TracedCases = {
    'passes': ('passed', []),
    'says what the device lacks': ('skipped', []),
    'fails, twice': ('failed', ['SecondGPUTraceCases.cpp:', ': width == 2 is 1 == 2; logged: the frame of two lines, height := 3',
                                'the second failure']),
    'throws': ('failed', ['exception: the device is lost; logged: in the frame']),
    'compares what throws': ('failed', ['ThrowDeviceLost() == 1 threw', 'the device is lost']),
    'runs after the others': ('passed', []),
}


def check_trace(tests):
    """Whether run reads the results of StrataTests' own cases as they are. Needs no device."""
    excluded = 'left out, by a name with a comma and a back\\slash'
    failed = []
    with tempfile.TemporaryDirectory(prefix='StrataSecondGPUTrace') as directory:
        path = os.path.join(directory, 'List.json')
        with open(path, 'w', encoding='utf-8') as file:
            json.dump({'Suites': [c_TraceSuite], 'Excluded': [{'Reason': 'left out', 'Cases': [case_key(c_TraceSuite, excluded)]}],
                       'KnownFailures': [{'Reason': 'known', 'Cases': [case_key(c_TraceSuite, 'throws')]}]}, file)
        report = run_list(tests + [c_NoSkip], load_list(path), directory, quiet=True)
        with open(os.path.join(directory, 'report.json'), encoding='utf-8') as file:
            if json.load(file) != report:
                failed.append('report.json differs from the report')
    results = {result['case']: result for result in report['results']}
    if set(results) != set(c_TracedCases):
        failed.append('the cases are %s' % sorted(results))
    for name, (expected, texts) in c_TracedCases.items():
        result = results.get(name)
        failures = ' || '.join(result['failures']) if result else ''
        if result and (result['result'] != expected or bool(failures) != bool(texts) or any(text not in failures for text in texts)):
            failed.append('"%s" reads as %s: %s' % (name, result['result'], failures))
    if report['skipped'] != [case_key(c_TraceSuite, 'says what the device lacks') + ': no ray tracing']:
        failed.append('skipped: %s' % report['skipped'])
    if report['problems'] or report['excluded'] != 1 or len(report['known']) != 1 or len(report['new']) != 2:
        failed.append('problems %s, %d excluded, %d known, %d new' % (report['problems'], report['excluded'], len(report['known']), len(report['new'])))
    for failure in failed:
        print('FAIL: %s' % failure)
    print('SecondGPU trace: %s' % ('StrataTests prints what the tool reads' if not failed else '%d failures' % len(failed)))
    return 0 if not failed else 1


def selftest():
    failed = []

    def check(condition, message):
        if not condition:
            failed.append(message)

    def failures_of(report, key):
        return ' || '.join(failure for result in report['results'] if case_key(result['suite'], result['case']) == key
                           for failure in result['failures'])

    # Every run but the one of the case that hangs leaves a case the usual minutes: a busy machine may stall a process.
    tests = c_FakeCommand
    all_but_hang = ['GPU.Good', 'GPU.Bad', 'GPU.Crash', 'GPU.Exit', 'GPU.Window', 'GPU.Slow']
    crash = case_key('GPU.Crash', 'crashes')
    document = {
        'Driver': 'llvmpipe',
        'Suites': ['GPU*'],
        'Excluded': [{'Reason': 'no display', 'Suites': ['GPU.Window*']},
                     {'Reason': 'slow', 'Cases': [case_key('GPU.Slow', 'left out, too slow')]}],
        'KnownFailures': [{'Reason': 'rounds differently', 'Cases': [case_key('GPU.Bad', 'fails as known'), case_key('GPU.Bad', 'was known and passes')]},
                          {'Reason': 'crashes the driver', 'Cases': [crash]}],
    }
    with tempfile.TemporaryDirectory(prefix='StrataSecondGPUSelftest') as directory:

        def load(changes):
            path = os.path.join(directory, 'List.json')
            with open(path, 'w', encoding='utf-8') as file:
                json.dump(dict(document, **changes), file)
            return load_list(path)

        def names(results):
            return sorted(case_key(result['suite'], result['case']) for result in results)

        whole = load({})
        report = run_list(tests, whole, os.path.join(directory, 'whole'), only=all_but_hang, quiet=True)
        check(names(report['new']) == ['GPU.Bad / fails anew'], 'new failures: %s' % names(report['new']))
        check(names(report['known']) == ['GPU.Bad / fails as known', crash], 'known failures: %s' % names(report['known']))
        check(report['fixed'] == ['GPU.Bad / was known and passes'], 'fixed: %s' % report['fixed'])
        check(report['skipped'] == ['GPU.Good / traces rays: no ray tracing'], 'skipped: %s' % report['skipped'])
        check(report['counts'] == {'passed': 7, 'failed': 3, 'skipped': 1} and report['excluded'] == 2,
              'counts: %s, %s excluded' % (report['counts'], report['excluded']))
        check(len(report['problems']) == 1 and 'GPU.Exit' in report['problems'][0] and 'exit code 7' in report['problems'][0],
              'an exit code nothing explains is not a problem: %s' % report['problems'])
        check(not report['passed'], 'a run with new failures passes')
        anew = failures_of(report, 'GPU.Bad / fails anew')
        check(anew == 'StrataTests/src/Test.cpp:12: a == b is 1 == 2; logged: frame := 3', 'details: %s' % anew)
        check(report['errors'] == ['2 times, first in GPU.Bad: Vulkan: image 0x12ab is 14 wide'], 'errors: %s' % report['errors'])
        crashed = failures_of(report, crash)
        check('exit code 139' in crashed and 'the last words' in crashed, 'crash: %s' % crashed)
        check(os.path.isfile(os.path.join(directory, 'whole', 'report.json')) and os.path.isfile(os.path.join(directory, 'whole', 'GPU.Bad.log')),
              'report.json or a suite\'s log is missing')
        check('FAILED: 7 passed, 3 failed (2 of them known, 0 unsteady), 1 skipped, 0 not run, 2 excluded' in summarize(report), 'summary: %s' % summarize(report))

        # A case that hangs is ended after its own time, counted from its start, and the suite goes on after it.
        report = run_list(tests, whole, os.path.join(directory, 'hang'), only=['GPU.Hang'], case_seconds=10.0, quiet=True)
        check(names(report['new']) == ['GPU.Hang / hangs'] and report['counts'] == {'passed': 1, 'failed': 1}, 'hang: %s' % report)
        check('ran longer than 10 s' in failures_of(report, 'GPU.Hang / hangs'), 'hang: %s' % failures_of(report, 'GPU.Hang / hangs'))

        # A case that runs though it is excluded shifts the others: nothing of the suite counts as passed.
        report = run_list(tests + ['--fake-ignores-exclusion'], whole, os.path.join(directory, 'order'), only=['GPU.Slow'], quiet=True)
        check(len(report['problems']) == 1 and '"GPU.Slow / left out, too slow" ran where "GPU.Slow / quick"' in report['problems'][0]
              and report['counts'] == {'not run': 1} and not report['passed'], 'order: %s' % report)

        # A run that is told to stop reports what it had found, what had finished and what was running.
        both = ['GPU.Good', 'GPU.Hang']

        def wait_until_hanging(out):
            """Until the run's own report says that all but the case that hangs has run."""
            path = os.path.join(out, 'report.json')
            until = time.monotonic() + 60.0
            while time.monotonic() < until:
                if os.path.isfile(path):
                    try:
                        with open(path, encoding='utf-8') as file:
                            report = json.load(file)
                        if report['running'] == ['GPU.Hang / hangs'] and len(report['finished']) == 1:
                            return True
                    except (OSError, ValueError):
                        pass  # Windows refuses to open a file that is being replaced
                time.sleep(0.1)
            return False

        ending = Ending()
        stopped = os.path.join(directory, 'stopped')
        stopper = threading.Thread(target=lambda: (wait_until_hanging(stopped), ending.end('SIGTERM')))
        stopper.start()
        report = run_list(tests, whole, stopped, only=both, quiet=True, ending=ending)
        stopper.join()
        check(report['problems'] and 'ended from outside by SIGTERM' in report['problems'][0] and not report['passed'] and report['complete'],
              'stopped: %s' % report['problems'])
        check(report['running'] == ['GPU.Hang / hangs'] and report['notRun'] == ['GPU.Hang / after the hang'] and not report['new'],
              'stopped: %s ran, %s did not run' % (report['running'], report['notRun']))
        check(len(report['finished']) == 1 and report['finished'][0].startswith('GPU.Good: 2 passed, 1 skipped'), 'stopped: %s had finished' % report['finished'])
        check(describe_not_run(report) == ['GPU.Hang / after the hang'], 'stopped: %s' % describe_not_run(report))

        # The program itself, killed without a word: the report it kept says the same, to whoever asks for it on GitHub.
        environment = dict(os.environ, GITHUB_ACTIONS='true')
        itself = [sys.executable, '-I', os.path.abspath(__file__)]
        options = ['--list', os.path.join(directory, 'List.json'), '--out']
        load({})

        def start_run(out):
            return subprocess.Popen(itself + ['run', '--tests', sys.executable, '--fake'] + ['--suite=' + suite for suite in both] + options + [out],
                                    stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=environment)

        def interrupted(out):
            result = subprocess.run(itself + ['interrupted'] + options + [out], capture_output=True, env=environment, timeout=60)
            return result.returncode, result.stdout.decode('utf-8', errors='replace')

        def check_ended(output, words, what):
            check('::error title=Problems::' in output and words in output and '::GPU.Hang / hangs' in output
                  and '::notice title=Suites that had finished::GPU.Good: 2 passed, 1 skipped' in output, '%s: %s' % (what, output))

        killed = os.path.join(directory, 'killed')
        process = start_run(killed)
        hanging = wait_until_hanging(killed)
        process.kill()
        output = process.communicate(timeout=60)[0].decode('utf-8', errors='replace')
        check(hanging, 'killed: the run did not get to the case that hangs: %s' % output)
        code, output = interrupted(killed)
        check(code == 0, 'killed: interrupted ends with exit code %d' % code)
        check_ended(output, 'was killed from outside', 'killed')
        code, output = interrupted(stopped)
        check(code == 0 and '::' not in output, 'a run that reported itself is reported again: %s' % output)
        code, output = interrupted(os.path.join(directory, 'nowhere'))
        check(code == 0 and 'no run left a report' in output and '::' not in output, 'interrupted without a run: %s' % output)

        # Told to stop, it says so before it ends. (Windows has no signal to send for that.)
        if os.name == 'posix':
            told = os.path.join(directory, 'told')
            process = start_run(told)
            hanging = wait_until_hanging(told)
            process.send_signal(signal.SIGTERM)
            output = process.communicate(timeout=60)[0].decode('utf-8', errors='replace')
            check(hanging and process.returncode == 1, 'told to stop: exit code %s: %s' % (process.returncode, output))
            check_ended(output, 'ended from outside by SIGTERM', 'told to stop')

        # The memory of each case, where the system tells it: a peak counts for the case that had it, not for the next one.
        if read_kilobytes('/proc/self/status').get('VmHWM'):
            report = run_list(tests, whole, os.path.join(directory, 'memory'), only=['GPU.Memory'], quiet=True)
            held = {result['case']: result['megabytes'] for result in report['results']}
            check(held['holds much'] >= c_FakeMegabytes > held['holds little'] > 0, 'memory: %s' % held)
            check(report['memory'].get('total', 0) > report['memory'].get('leastAvailable', 0) > 0, 'memory of the machine: %s' % report['memory'])
            check(report['largest'][0] == 'GPU.Memory / holds much %d MB' % held['holds much'] and len(describe_memory(report)) == 2,
                  'memory: %s' % report['largest'])

        # A machine that runs short of memory: the case that holds it is ended and runs again after the others, alone. When it
        # is short then too, the case has failed.
        def make_machine(out, times):
            """A machine that is short of memory once each time that the case runs which holds much, for its first so many runs."""
            shortages = []

            def read():
                try:
                    with open(os.path.join(out, 'report.json'), encoding='utf-8') as file:
                        report = json.load(file)
                except (OSError, ValueError):
                    return {}
                # The report is up to a second old: a run of the case counts once the one before was seen to have ended.
                short = 'GPU.Memory / holds much' in report['running'] and len(report['postponed']) == len(shortages) < times
                if short:
                    shortages.append(report['minutes'])
                return {'total': 9000, 'available': 10 if short else 8000, 'swapUsed': 0}

            return read

        for times, expected in ((1, {'passed': 4, 'skipped': 1}), (2, {'passed': 3, 'skipped': 1, 'failed': 1})):
            out = os.path.join(directory, 'short%d' % times)
            report = run_list(tests, whole, out, only=['GPU.Memory', 'GPU.Good'], jobs=1, quiet=True, machine=make_machine(out, times))
            check(report['counts'] == expected and len(report['postponed']) == 1 and 'GPU.Memory / holds much: its process held' in report['postponed'][0]
                  and 'the machine had 10 MB left' in report['postponed'][0], 'short of memory %d times: %s, %s' % (times, report['counts'], report['postponed']))
            check(report['passed'] == (times == 1) and not report['problems'] and not report['running'], 'short of memory %d times: %s' % (times, report['problems']))
            check(times == 1 or 'though it ran alone' in failures_of(report, 'GPU.Memory / holds much'), 'short of memory: %s' % failures_of(report, 'GPU.Memory / holds much'))

        # While the case that was told to end has not, no other is; one that ended by itself just then does not stop the next.
        process = subprocess.Popen(itself + ['--fake-tests'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        suite = SuiteRun(tests, 'GPU.Memory', ['first', 'second'], [], directory, 1.0, 0.0, Ending())
        watch = Watch(None, None, [suite], directory, time.monotonic(), lambda: {'total': 1000, 'available': 10, 'swapUsed': 0})
        told = []
        for result in (suite.results[0], suite.results[0], suite.results[1]):
            if not suite.current or suite.current[1] is not result:
                suite.current = (process, result, 0.0)
            suite.short = None
            watch.sample()
            told.append(suite.short[0]['case'] if suite.short else '')
        process.wait(timeout=60)
        check(told == ['first', '', 'second'], 'told to end for memory: %s' % told)

        # What the list calls known fails and nothing else does: the run passes.
        settled = load({'KnownFailures': [{'Reason': 'r', 'Cases': ['GPU.Bad / fails as known', 'GPU.Bad / fails anew']}]})
        report = run_list(tests, settled, os.path.join(directory, 'settled'), only=['GPU.Good', 'GPU.Bad', 'GPU.Slow'], quiet=True)
        check(report['passed'] and report['counts'] == {'passed': 4, 'skipped': 1, 'failed': 2}, 'settled: %s' % report)

        # An unsteady case may pass or fail, but not end the program.
        unsteady = load({'KnownFailures': [], 'Unsteady': [{'Reason': 'r', 'Cases': ['GPU.Bad / fails as known', 'GPU.Bad / was known and passes', crash]}]})
        report = run_list(tests, unsteady, os.path.join(directory, 'unsteady'), only=['GPU.Bad', 'GPU.Crash'], quiet=True)
        check(names(report['unsteady']) == ['GPU.Bad / fails as known'] and report['unsteadyRan'] == 3 and not report['fixed'],
              'unsteady: %s of %d' % (names(report['unsteady']), report['unsteadyRan']))
        check(names(report['new']) == ['GPU.Bad / fails anew', crash], 'new with unsteady: %s' % names(report['new']))

        # Names nothing has any more.
        stale = load({'Excluded': [{'Reason': 'r', 'Suites': ['GPU.Gone'], 'Cases': ['GPU.Good / gone']}],
                      'KnownFailures': [{'Reason': 'r', 'Cases': ['GPU.Good / went']}]})
        report = run_list(tests, stale, os.path.join(directory, 'stale'), only=['GPU.Good'], quiet=True)
        check(len(report['problems']) == 3 and not report['passed'], 'stale: %s' % report['problems'])

        # The time runs out: what did not run is named, and the run fails.
        report = run_list(tests, whole, os.path.join(directory, 'late'), only=['GPU.Hang'], jobs=1, minutes=4.0 / 60.0, quiet=True)
        check('GPU.Hang / after the hang' in report['notRun'] and not report['passed'], 'late: %s' % report['notRun'])

        for changes, words in (({'Suites': []}, 'Suites is empty'), ({'Known': []}, 'unknown members'),
                               ({'KnownFailures': [{'Cases': ['a']}]}, 'no Reason'), ({'Excluded': [{'Reason': 'r'}]}, 'must hold'),
                               ({'KnownFailures': [{'Reason': 'r', 'Cases': ['a', 'a']}]}, 'already'),
                               ({'KnownFailures': [{'Reason': 'r', 'Cases': ['a']}], 'Unsteady': [{'Reason': 'r', 'Cases': ['a']}]}, 'already')):
            try:
                load(changes)
                check(False, 'a list with %s loads' % changes)
            except ListError as error:
                check(words in str(error), 'the error for %s is "%s"' % (changes, error))

    device = parse_device(c_FakeDevice)
    check(c_SourcePrefix.sub('', 'G:\\a\\StrataTests\\src\\A.cpp:1: b') == 'StrataTests\\src\\A.cpp:1: b', 'a source path of Windows')
    check(device == {'device': 'llvmpipe (LLVM 20.1.2, 256 bits)', 'driver': 'llvmpipe', 'driverInfo': 'Mesa 25.0.7',
                     'vulkan': '1.4.305 (4210993)', 'rayQueries': True, 'clipDistances': '8'}, 'device: %s' % device)
    check(not parse_device(c_FakeDevice.replace('rayQuery = true', 'rayQuery = false'))['rayQueries'], 'device: rays without the feature')
    check(parse_device(c_FakeDevice.replace('shaderClipDistance   ', 'shaderCullDistance   '))['clipDistances'] == '0',
          'device: clip distances without the feature')
    check(parse_device('Cannot create a Vulkan instance.') is None, 'device: a machine without a driver has one')
    lines = list(annotate('error', 'A, b', '100%\n' + 'x' * 5000 + '\nend'))
    check(len(lines) == 3 and lines[0] == '::error title=A%2C b (1 of 3)::100%25' and lines[2].endswith('::end'),
          'annotations: %s' % [line[:60] for line in lines])

    for failure in failed:
        print('FAIL: %s' % failure)
    print('SecondGPU self-test: %s' % ('passed' if not failed else '%d failures' % len(failed)))
    return 0 if not failed else 1


def end_on_signals():
    """An Ending that the signals which tell a program to stop bring about."""
    ending = Ending()
    for number in (signal.SIGTERM, signal.SIGINT):
        signal.signal(number, lambda received, _: ending.end(signal.Signals(received).name))
    return ending


def main():
    if len(sys.argv) > 1 and sys.argv[1] == '--fake-tests':
        return fake_tests(sys.argv[2:])
    parser = argparse.ArgumentParser(description='Runs the GPU suites on a second driver and compares what fails with a list.')
    parser.add_argument('command', nargs='?', choices=['device', 'run', 'interrupted', 'names', 'trace'])
    parser.add_argument('--list', default=c_DefaultList, help='The list (default: StrataTests/SecondGPU.json)')
    parser.add_argument('--tests', help='run, names, trace: the StrataTests program')
    parser.add_argument('--out', help='run, interrupted: the folder for report.json and the suites\' logs')
    parser.add_argument('--suite', action='append', help='run: only the suites of the list this pattern matches (repeatable)')
    parser.add_argument('--jobs', type=int, default=2, help='run: suites side by side (default 2)')
    parser.add_argument('--case-seconds', type=float, default=300.0, help='run: seconds a case may take (default 300)')
    parser.add_argument('--minutes', type=float, default=0.0, help='run: minutes after which nothing more runs (0: no limit)')
    parser.add_argument('--selftest', action='store_true', help='Check the tool against a stand-in program')
    parser.add_argument('--fake', action='store_true', help=argparse.SUPPRESS)  # The self-test's: runs the stand-in as --tests
    arguments = parser.parse_args()
    if arguments.selftest:
        return selftest()
    if not arguments.command:
        parser.error('a command (device, run, interrupted, names, trace) or --selftest is needed')
    try:
        tests_list = load_list(arguments.list)
        if arguments.command == 'device':
            return show_device(tests_list['Driver'])
        if arguments.command == 'interrupted':
            if not arguments.out:
                parser.error('interrupted needs --out')
            show_interrupted(arguments.out, tests_list)
            return 0
        if not arguments.tests:
            parser.error('%s needs --tests' % arguments.command)
        tests = [os.path.abspath(arguments.tests)] if not arguments.fake else c_FakeCommand
        if arguments.command == 'names':
            return check_names(tests, tests_list)
        if arguments.command == 'trace':
            return check_trace(tests)
        if not arguments.out:
            parser.error('run needs --out')
        if arguments.jobs < 1 or arguments.case_seconds <= 0 or arguments.minutes < 0:
            parser.error('--jobs and --case-seconds must be positive, --minutes not negative')
        report = run_list(tests, tests_list, arguments.out, arguments.suite, arguments.jobs,
                          arguments.case_seconds, arguments.minutes, ending=end_on_signals())
    except (ListError, OSError, subprocess.TimeoutExpired) as error:
        print('SecondGPU: %s' % error, file=sys.stderr)
        return c_ExitUsage
    print_report(report, tests_list)
    return 0 if report['passed'] else 1


if __name__ == '__main__':
    sys.exit(main())
