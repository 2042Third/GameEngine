#!/usr/bin/env python3
"""Runs a command while it holds the perf lock, so that the measurements of agents run by one user on a machine never
overlap: interleaved A/Bs run under the lock (the method of wave 4's plan, Docs/Plans/Wave4/mac.md, "Perf on the Mac",
in git history at fd7e1489). The lock lives in the user's temporary directory: every process that shares it must see the
same one (TMPDIR on Linux and macOS, TEMP on Windows).

    python Tools/PerfLock.py --label <who> -- <command> [arguments...]
    python Tools/PerfLock.py --status
    python Tools/PerfLock.py --selftest

The lock is a file in the user's temporary directory, locked with the operating system's file locks (fcntl on Linux and
macOS, msvcrt on Windows), so it is released whenever its holder ends, also when it crashes. A holder file beside it names
who holds it, since when and what runs, for --status.

- Waits for the lock up to --wait minutes (30 by default), then exits 75 without running the command.
- Ends the command after --limit minutes (25 by default) and exits 124; otherwise exits with the command's exit code.
  The command runs in a process group of its own, which is ended whole (also what it leaves running, and when the lock
  is interrupted) before the lock is released, so nothing it started measures afterwards.
- Prints a line to stderr when it has to wait, naming the holder, and when it starts the command.
- Gives the command its own standard streams, also to a windowed program on Windows (StrataEditor, StrataRuntime), which
  Windows would otherwise start without any: `PerfLock.py ... -- StrataEditor --version > file` writes the line.
- --lock-directory uses another lock than the user's (the self-test's private one); --selftest checks the streams and the
  exit codes with a console and, on Windows, a windowed Python (pythonw beside the interpreter), under a private lock.

Exit codes: the command's, 75 when the lock was not acquired in time, 124 when the command ran out of time, 2 for usage
errors. Only the standard library is used.
"""

import argparse
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time

if os.name == 'nt':
    import msvcrt
else:
    import fcntl

c_ExitNotAcquired = 75
c_ExitTimedOut = 124
c_LockDirectory = os.path.join(tempfile.gettempdir(), 'StrataPerfLock')
c_LockFileName = 'perf.lock'
c_HolderFileName = 'holder.json'


def try_lock(handle):
    """Takes the lock without waiting; False when another process holds it."""
    try:
        if os.name == 'nt':
            handle.seek(0)
            msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            fcntl.flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        return True
    except OSError:
        return False


def unlock(handle):
    if os.name == 'nt':
        handle.seek(0)
        msvcrt.locking(handle.fileno(), msvcrt.LK_UNLCK, 1)
    else:
        fcntl.flock(handle.fileno(), fcntl.LOCK_UN)


def standard_stream(descriptor):
    """This process's standard stream with the descriptor, or None when it has none (a closed or invalid one)."""
    try:
        os.fstat(descriptor)
        return descriptor
    except OSError:
        return None


def start(command):
    """Starts the command in a process group of its own, so that it can be ended with everything it starts."""
    if os.name == 'nt':
        # Windows hands a console program this process's standard handles by itself, but a windowed (GUI-subsystem) one
        # only those passed explicitly: without them StrataEditor --version would print nowhere.
        return subprocess.Popen(command, stdin=standard_stream(0), stdout=standard_stream(1), stderr=standard_stream(2),
            creationflags=subprocess.CREATE_NEW_PROCESS_GROUP)
    return subprocess.Popen(command, start_new_session=True)


def end_tree(process):
    """Ends the command and every process it started, so that none of them measures after the lock is released."""
    if os.name == 'nt':
        if process.poll() is None:
            subprocess.run(['taskkill', '/T', '/F', '/PID', str(process.pid)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    else:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            pass
    process.wait()


def read_holder(directory):
    try:
        with open(os.path.join(directory, c_HolderFileName), encoding='utf-8') as file:
            return json.load(file)
    except (OSError, ValueError):
        return None


def describe(holder):
    if not holder:
        return 'unknown holder'
    started = time.strftime('%H:%M:%S', time.localtime(holder.get('started', 0)))
    return '%s (pid %s, since %s): %s' % (holder.get('label', '?'), holder.get('pid', '?'), started, ' '.join(holder.get('command', [])))


def is_locked(directory):
    """Whether another process holds the lock now (takes and drops it when free)."""
    os.makedirs(directory, exist_ok=True)
    with open(os.path.join(directory, c_LockFileName), 'a+') as handle:
        if try_lock(handle):
            unlock(handle)
            return False
        return True


def run_locked(options, command):
    directory = options.lock_directory
    os.makedirs(directory, exist_ok=True)
    holder_file = os.path.join(directory, c_HolderFileName)
    with open(os.path.join(directory, c_LockFileName), 'a+') as handle:
        deadline = time.monotonic() + options.wait * 60.0
        announced = False
        while not try_lock(handle):
            if time.monotonic() >= deadline:
                print('PerfLock: not acquired within %g minutes, held by %s' % (options.wait, describe(read_holder(directory))), file=sys.stderr)
                return c_ExitNotAcquired
            if not announced:
                print('PerfLock: waiting for %s' % describe(read_holder(directory)), file=sys.stderr)
                announced = True
            time.sleep(2.0)
        try:
            with open(holder_file, 'w', encoding='utf-8') as file:
                json.dump({'label': options.label, 'pid': os.getpid(), 'started': time.time(), 'command': command}, file)
            print('PerfLock: %s runs %s' % (options.label, ' '.join(command)), file=sys.stderr)
            # What this process printed comes before the command's output in a file both write to.
            sys.stderr.flush()
            sys.stdout.flush()
            try:
                process = start(command)
            except OSError as error:
                print('PerfLock: cannot run %s: %s' % (command[0], error), file=sys.stderr)
                return 2
            # The command's group no longer gets the terminal's Ctrl+C: an interrupt or termination of the lock ends it.
            def interrupt(signum, frame):
                raise KeyboardInterrupt
            signals = [signal.SIGINT, signal.SIGBREAK if os.name == 'nt' else signal.SIGTERM]
            previous = {number: signal.signal(number, interrupt) for number in signals}
            try:
                code = process.wait(timeout=options.limit * 60.0)
                end_tree(process)  # What the command left running is ended too
                return code
            except subprocess.TimeoutExpired:
                end_tree(process)
                print('PerfLock: the command ran longer than %g minutes and was ended' % options.limit, file=sys.stderr)
                return c_ExitTimedOut
            except KeyboardInterrupt:
                end_tree(process)
                print('PerfLock: interrupted; the command was ended', file=sys.stderr)
                return 130
            finally:
                for number, handler in previous.items():
                    signal.signal(number, handler)
        finally:
            try:
                os.remove(holder_file)
            except OSError:
                pass
            unlock(handle)


def selftest():
    """Runs Python programs under a private lock with their output sent to files, as `> file 2> file` does, and checks
    that what they print and their exit codes arrive: a console Python everywhere, a windowed one (pythonw) on Windows,
    which Windows starts without standard handles unless they are passed."""
    programs = [('console', sys.executable)]
    if os.name == 'nt':
        windowed = os.path.join(os.path.dirname(sys.executable), 'pythonw.exe')
        if not os.path.isfile(windowed):
            print('selftest: no pythonw.exe beside %s, the windowed program the test runs' % sys.executable, file=sys.stderr)
            return 1
        programs.append(('windowed', windowed))
    script = 'import sys; sys.stdout.write("out of %s\\n" % sys.argv[1]); sys.stderr.write("err of %s\\n" % sys.argv[1]); sys.exit(7)'
    work = tempfile.mkdtemp(prefix='PerfLockSelftest')
    failures = []
    try:
        for name, program in programs:
            output_path = os.path.join(work, name + '.out')
            error_path = os.path.join(work, name + '.err')
            with open(output_path, 'wb') as output, open(error_path, 'wb') as error:
                code = subprocess.call([sys.executable, '-I', os.path.abspath(__file__), '--label', 'selftest', '--wait', '1',
                    '--limit', '2', '--lock-directory', os.path.join(work, 'Lock'), '--', program, '-I', '-c', script, name],
                    stdin=subprocess.DEVNULL, stdout=output, stderr=error, timeout=180)
            with open(output_path, 'rb') as file:
                printed = file.read().decode('utf-8', 'replace').replace('\r\n', '\n')
            with open(error_path, 'rb') as file:
                errors = file.read().decode('utf-8', 'replace').replace('\r\n', '\n')
            if code != 7:
                failures.append('%s: exit code %d, expected the program\'s 7 (stderr: %r)' % (name, code, errors))
            if printed != 'out of %s\n' % name:
                failures.append('%s: stdout was %r' % (name, printed))
            if 'err of %s\n' % name not in errors or 'PerfLock: selftest runs ' not in errors:
                failures.append('%s: stderr was %r' % (name, errors))
            if os.path.exists(os.path.join(work, 'Lock', c_HolderFileName)):
                failures.append('%s: the holder file stayed after the run' % name)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    for failure in failures:
        print('selftest: ' + failure, file=sys.stderr)
    print('selftest: %s' % ('failed' if failures else 'passed (%s)' % ', '.join(name for name, _ in programs)))
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description='Runs a command under the perf lock of the user\'s temporary directory.')
    parser.add_argument('--label', help='who measures (an agent\'s stream key, a person\'s name)')
    parser.add_argument('--wait', type=float, default=30.0, help='minutes to wait for the lock (default 30)')
    parser.add_argument('--limit', type=float, default=25.0, help='minutes the command may run (default 25)')
    parser.add_argument('--status', action='store_true', help='print who holds the lock and exit')
    parser.add_argument('--lock-directory', default=c_LockDirectory,
        help='the lock\'s directory (default: StrataPerfLock in the user\'s temporary directory, which every measurement shares)')
    parser.add_argument('--selftest', action='store_true', help='check that commands get the standard streams and exit codes')
    parser.add_argument('command', nargs=argparse.REMAINDER, help='-- <command> [arguments...]')
    options = parser.parse_args()

    if options.selftest:
        return selftest()
    if options.status:
        directory = options.lock_directory
        print('held by ' + describe(read_holder(directory)) if is_locked(directory) else 'free')
        return 0
    command = options.command[1:] if options.command[:1] == ['--'] else options.command
    if not command or not options.label:
        parser.print_usage(sys.stderr)
        print('PerfLock.py: --label and a command after -- are required', file=sys.stderr)
        return 2
    return run_locked(options, command)


if __name__ == '__main__':
    sys.exit(main())
