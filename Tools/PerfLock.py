#!/usr/bin/env python3
"""Runs a command while it holds the perf lock or a build slot, so that the measurements of agents run by one user on a
machine never overlap and no more builds run at once than the machine's memory holds: interleaved A/Bs run under the
lock (the method of wave 4's plan, Docs/Plans/Wave4/mac.md, "Perf on the Mac", in git history at fd7e1489). The locks
live in the user's temporary directory: every process that shares them must see the same one (TMPDIR on Linux and macOS,
TEMP on Windows), and every agent calls the main checkout's copy of this file, so that all follow one queue.

    python Tools/PerfLock.py --label <who> [--priority] -- <command> [arguments...]
    python Tools/PerfLock.py --kind build --label <who> [--priority] [--slots-all] -- <command> [arguments...]
    python Tools/PerfLock.py --status
    python Tools/PerfLock.py --selftest

Two kinds of lock:
- `--kind gpu` (the default): one holder at a time, for GPU tests, timed runs, captures and windowed programs. Its lock
  is a file in StrataPerfLock, locked with the operating system's file locks (fcntl on Linux and macOS, msvcrt on
  Windows), so it is released whenever its holder ends, also when it crashes. A holder file beside it names who holds
  it, since when and what runs, for --status. Copies of this tool without tickets lock the same file, so they and this
  one never hold it together (they only compete outside the queue).
- `--kind build`: a semaphore of four slots (--slots overrides the count) in StrataBuildLock, one locked file a slot,
  for every build. --slots-all takes every slot (a perf hour with no build beside it).

Waiters are served fairly: each writes a ticket (arrival time, pid, label, class) into the lock's directory and keeps
it locked while it lives; only the first live ticket tries to take the lock. Tickets with --priority (the GI lane, the
lander) come before the others; within a class tickets go by arrival; a normal ticket that has waited two hours counts
as priority (it then goes by its arrival among them), so nobody starves. The tickets of processes that ended without
removing theirs (their file lock is free) are skipped and removed.

- Waits up to --wait minutes (30 by default), then exits 75 without running the command.
- Ends the command after --limit minutes (25 by default) and exits 124; otherwise exits with the command's exit code.
  The command runs in a process group of its own, which is ended whole (also what it leaves running, and when the lock
  is interrupted) before the lock is released, so nothing it started measures afterwards.
- Prints a line to stderr when it has to wait, naming the holders and how many tickets are ahead, and when it starts the
  command.
- Gives the command its own standard streams, also to a windowed program on Windows (StrataEditor, StrataRuntime), which
  Windows would otherwise start without any: `PerfLock.py ... -- StrataEditor --version > file` writes the line.
- --status lists both locks: their holders and the tickets waiting, in the order they will be served.
- --lock-directory and --build-lock-directory use other locks than the user's (the self-test's private ones);
  --poll-seconds and --promote-minutes change the timing (the self-test's short waits); --selftest checks the streams
  and the exit codes with a console and, on Windows, a windowed Python (pythonw beside the interpreter), and the
  queue's order, under private locks.

Exit codes: the command's, 75 when the lock was not acquired in time, 124 when the command ran out of time, 130 when it
was interrupted, 2 for usage errors. Only the standard library is used.
"""

import argparse
import json
import os
import secrets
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
c_ExitInterrupted = 130
c_LockDirectory = os.path.join(tempfile.gettempdir(), 'StrataPerfLock')
c_BuildLockDirectory = os.path.join(tempfile.gettempdir(), 'StrataBuildLock')
c_LockFileName = 'perf.lock'
c_HolderFileName = 'holder.json'
c_DefaultBuildSlots = 4
c_DefaultPollSeconds = 1.0
c_DefaultPromoteMinutes = 120.0
c_TicketPrefix = 'ticket-'
c_TicketSuffix = '.json'
# Windows locks byte ranges, and a locked byte cannot be read by others: a ticket locks one byte far past its content,
# so that waiters can read the ticket while its owner holds it. flock (Linux, macOS) locks the whole file.
c_TicketLockOffset = 1 << 20
# A ticket file without valid content is one its owner is still writing, unless it is this old: then its owner died
# between creating and writing it.
c_UnwrittenTicketSeconds = 60.0


def try_lock(handle, offset=0):
    """Takes the lock without waiting; False when another handle holds it (also one of this process)."""
    try:
        if os.name == 'nt':
            handle.seek(offset)
            msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            fcntl.flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        return True
    except OSError:
        return False


def unlock(handle, offset=0):
    if os.name == 'nt':
        handle.seek(offset)
        msvcrt.locking(handle.fileno(), msvcrt.LK_UNLCK, 1)
    else:
        fcntl.flock(handle.fileno(), fcntl.LOCK_UN)


def remove_quietly(path, attempts=1):
    """Removes the file; on Windows another process that has it open (a waiter reading a ticket) makes the removal fail
    for a moment, so the owner of a file tries a few times. What stays is removed later as a dead ticket."""
    for attempt in range(attempts):
        try:
            os.remove(path)
            return
        except FileNotFoundError:
            return
        except OSError:
            if attempt + 1 < attempts:
                time.sleep(0.05)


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


def read_json(path):
    try:
        with open(path, encoding='utf-8') as file:
            return json.load(file)
    except (OSError, ValueError):
        return None


def read_holder(directory):
    return read_json(os.path.join(directory, c_HolderFileName))


def describe(holder):
    if not holder:
        return 'unknown holder'
    started = time.strftime('%H:%M:%S', time.localtime(holder.get('started', 0)))
    return '%s (pid %s, since %s): %s' % (holder.get('label', '?'), holder.get('pid', '?'), started, ' '.join(holder.get('command', [])))


def is_file_locked(path):
    """Whether another process holds the lock file now (takes and drops it when free)."""
    with open(path, 'a+') as handle:
        if try_lock(handle):
            unlock(handle)
            return False
        return True


def is_locked(directory):
    """Whether another process holds the GPU lock now."""
    os.makedirs(directory, exist_ok=True)
    return is_file_locked(os.path.join(directory, c_LockFileName))


# Tickets ---------------------------------------------------------------------------------------------------------------

def ticket_class(ticket, now):
    """'priority' for --priority tickets, 'promoted' for normal ones that waited long enough, else 'normal'. The time of
    promotion is the ticket's own, so that every waiter orders the queue alike whatever its options."""
    if ticket.get('priority'):
        return 'priority'
    if now >= ticket.get('promote_at', float('inf')):
        return 'promoted'
    return 'normal'


def ticket_order(ticket, now):
    """The key the queue is served by: the priority class (with promoted tickets) first, then arrival; the file name, which
    holds the arrival in nanoseconds, the pid and random digits, breaks ties."""
    return (0 if ticket_class(ticket, now) != 'normal' else 1, ticket.get('arrival', 0.0), ticket['name'])


def valid_ticket(data):
    return isinstance(data, dict) and isinstance(data.get('arrival'), (int, float)) and isinstance(data.get('promote_at'), (int, float))


def probe_ticket(directory, name):
    """The ticket's content while its owner lives; None when it is gone, still being written, or dead (then removed)."""
    path = os.path.join(directory, name)
    try:
        handle = open(path, 'rb')
    except OSError:
        return None  # Gone, or being removed by its owner
    with handle:
        try:
            content = handle.read(c_TicketLockOffset)
        except OSError:
            content = b''
        taken = try_lock(handle, c_TicketLockOffset)
        if taken:
            unlock(handle, c_TicketLockOffset)
        alive = not taken
        try:
            age = time.time() - os.fstat(handle.fileno()).st_mtime
        except OSError:
            age = 0.0
    try:
        data = json.loads(content.decode('utf-8'))
    except (UnicodeDecodeError, ValueError):
        data = None
    if not valid_ticket(data):
        data = None
    if alive:
        if data is None:
            return None  # Its owner locked it and is writing it
        data['name'] = name
        return data
    # Nobody holds the ticket: its owner ended without removing it (or is removing it now), or, for a ticket without
    # content, has not locked it yet; only an old one of those is dead.
    if data is not None or age > c_UnwrittenTicketSeconds:
        remove_quietly(path)
    return None


def list_tickets(directory, now, own=None):
    """The live tickets of the directory in the order they are served; removes dead ones. The caller's own ticket is
    taken as it is (it holds the ticket's lock, so probing it would only show it held)."""
    tickets = []
    try:
        names = os.listdir(directory)
    except OSError:
        names = []
    for name in names:
        if not (name.startswith(c_TicketPrefix) and name.endswith(c_TicketSuffix)):
            continue
        if own is not None and name == own.name:
            tickets.append(dict(own.data, name=name))
            continue
        ticket = probe_ticket(directory, name)
        if ticket is not None:
            tickets.append(ticket)
    tickets.sort(key=lambda ticket: ticket_order(ticket, now))
    return tickets


class Ticket:
    """A waiter's place in a queue: a file in the lock's directory that the waiter keeps locked while it lives."""

    def __init__(self, directory, data):
        self.data = data
        self.name = '%s%020d-%d-%s%s' % (c_TicketPrefix, time.time_ns(), os.getpid(), secrets.token_hex(4), c_TicketSuffix)
        self.path = os.path.join(directory, self.name)
        descriptor = os.open(self.path, os.O_RDWR | os.O_CREAT | os.O_EXCL | getattr(os, 'O_BINARY', 0), 0o600)
        self.handle = os.fdopen(descriptor, 'r+b')
        try:
            # A waiter probing the new, empty file holds its lock for a moment: try again.
            deadline = time.monotonic() + 10.0
            while not try_lock(self.handle, c_TicketLockOffset):
                if time.monotonic() >= deadline:
                    raise OSError('cannot lock the ticket %s' % self.path)
                time.sleep(0.01)
            self.handle.seek(0)
            self.handle.write(json.dumps(data).encode('utf-8'))
            self.handle.flush()
        except OSError:
            self.handle.close()
            self.handle = None
            remove_quietly(self.path, attempts=20)
            raise

    def leave(self):
        """Removes the ticket (more than once does nothing). POSIX removes it while it is locked, so no waiter sees it
        free; Windows cannot remove an open file, so it is unlocked and closed first."""
        if self.handle is None:
            return
        if os.name != 'nt':
            remove_quietly(self.path)
        try:
            unlock(self.handle, c_TicketLockOffset)
        except OSError:
            pass
        self.handle.close()
        self.handle = None
        if os.name == 'nt':
            remove_quietly(self.path, attempts=20)


def take_ticket(directory, options, command):
    arrival = time.time()
    return Ticket(directory, {'label': options.label, 'pid': os.getpid(), 'arrival': arrival,
        'promote_at': arrival + options.promote_minutes * 60.0, 'priority': bool(options.priority), 'kind': options.kind,
        'command': command})


def describe_ticket(ticket, now):
    waited = max(0.0, now - ticket.get('arrival', now)) / 60.0
    return '%s (pid %s, %s, waiting %.0f min): %s' % (ticket.get('label', '?'), ticket.get('pid', '?'), ticket_class(ticket, now),
        waited, ' '.join(ticket.get('command', [])))


# Locks -----------------------------------------------------------------------------------------------------------------

class GPULock:
    """The perf lock: one holder. The same perf.lock as copies of this tool without tickets, so both exclude each other."""

    def __init__(self, directory):
        self.directory = directory
        self.handle = open(os.path.join(directory, c_LockFileName), 'a+')
        self.held = False

    def try_acquire(self):
        self.held = try_lock(self.handle)
        return self.held

    def describe_holders(self):
        return describe(read_holder(self.directory))

    def write_holder(self, holder):
        with open(os.path.join(self.directory, c_HolderFileName), 'w', encoding='utf-8') as file:
            json.dump(holder, file)

    def release(self):
        if self.held:
            remove_quietly(os.path.join(self.directory, c_HolderFileName))
            unlock(self.handle)
            self.held = False
        self.handle.close()


def slot_lock_path(directory, index):
    return os.path.join(directory, 'slot%d.lock' % index)


def slot_holder_path(directory, index):
    return os.path.join(directory, 'slot%d.json' % index)


class BuildSlots:
    """The build semaphore: a locked file a slot. A builder takes one free slot; --slots-all takes every one, keeping
    those it has while it waits for the rest (it is first in the queue, so no other builder takes them)."""

    def __init__(self, directory, count, take_all):
        self.directory = directory
        self.count = count
        self.take_all = take_all
        self.held = {}

    def try_acquire(self):
        for index in range(self.count):
            if index in self.held:
                continue
            handle = open(slot_lock_path(self.directory, index), 'a+')
            if try_lock(handle):
                self.held[index] = handle
                if not self.take_all:
                    return True
            else:
                handle.close()
        return len(self.held) == self.count

    def describe_holders(self):
        holders = [read_json(slot_holder_path(self.directory, index)) for index in range(self.count) if index not in self.held]
        return '%d of %d slots: %s' % (self.count - len(self.held), self.count,
            '; '.join(describe(holder) for holder in holders) or 'none')

    def write_holder(self, holder):
        for index in self.held:
            with open(slot_holder_path(self.directory, index), 'w', encoding='utf-8') as file:
                json.dump(dict(holder, slot=index), file)

    def release(self):
        for index, handle in self.held.items():
            remove_quietly(slot_holder_path(self.directory, index))
            unlock(handle)
            handle.close()
        self.held = {}


# Running ---------------------------------------------------------------------------------------------------------------

def wait_for_turn(options, directory, resource, ticket):
    """Waits until the ticket is first and the lock is taken; False when --wait ran out."""
    deadline = time.monotonic() + options.wait * 60.0
    announced = False
    while True:
        now = time.time()
        tickets = list_tickets(directory, now, own=ticket)
        position = next((index for index, entry in enumerate(tickets) if entry['name'] == ticket.name), 0)
        if position == 0 and resource.try_acquire():
            return True
        if time.monotonic() >= deadline:
            print('PerfLock: not acquired within %g minutes, held by %s' % (options.wait, resource.describe_holders()), file=sys.stderr)
            return False
        if not announced:
            print('PerfLock: waiting for %s; %d ahead in the queue' % (resource.describe_holders(), position), file=sys.stderr)
            sys.stderr.flush()
            announced = True
        time.sleep(options.poll_seconds)


def run_command(options, command):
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
        return c_ExitInterrupted
    finally:
        for number, handler in previous.items():
            signal.signal(number, handler)


def run_locked(options, command):
    if options.kind == 'build':
        directory = options.build_lock_directory
        os.makedirs(directory, exist_ok=True)
        resource = BuildSlots(directory, options.slots, options.slots_all)
    else:
        directory = options.lock_directory
        os.makedirs(directory, exist_ok=True)
        resource = GPULock(directory)
    try:
        try:
            ticket = take_ticket(directory, options, command)
        except OSError as error:
            print('PerfLock: cannot queue in %s: %s' % (directory, error), file=sys.stderr)
            return c_ExitNotAcquired
        try:
            if not wait_for_turn(options, directory, resource, ticket):
                return c_ExitNotAcquired
        except KeyboardInterrupt:
            print('PerfLock: interrupted while waiting', file=sys.stderr)
            return c_ExitInterrupted
        finally:
            ticket.leave()
        resource.write_holder({'label': options.label, 'pid': os.getpid(), 'started': time.time(), 'command': command,
            'priority': bool(options.priority)})
        return run_command(options, command)
    finally:
        resource.release()


def print_status(options):
    now = time.time()
    directory = options.lock_directory
    os.makedirs(directory, exist_ok=True)
    print('GPU lock (%s): %s' % (directory, 'held by ' + describe(read_holder(directory)) if is_locked(directory) else 'free'))
    print_queue(list_tickets(directory, now), now)

    directory = options.build_lock_directory
    os.makedirs(directory, exist_ok=True)
    held = [index for index in range(options.slots) if is_file_locked(slot_lock_path(directory, index))]
    print('Build slots (%s): %d of %d held' % (directory, len(held), options.slots))
    for index in held:
        print('  slot %d: %s' % (index, describe(read_json(slot_holder_path(directory, index)))))
    print_queue(list_tickets(directory, now), now)


def print_queue(tickets, now):
    if not tickets:
        print('  queue: empty')
        return
    print('  queue:')
    for position, ticket in enumerate(tickets, 1):
        print('    %d. %s' % (position, describe_ticket(ticket, now)))


# Self-test -------------------------------------------------------------------------------------------------------------

def selftest_streams(work):
    """Runs Python programs under a private lock with their output sent to files, as `> file 2> file` does, and checks
    that what they print and their exit codes arrive: a console Python everywhere, a windowed one (pythonw) on Windows,
    which Windows starts without standard handles unless they are passed."""
    programs = [('console', sys.executable)]
    if os.name == 'nt':
        windowed = os.path.join(os.path.dirname(sys.executable), 'pythonw.exe')
        if not os.path.isfile(windowed):
            return ['no pythonw.exe beside %s, the windowed program the test runs' % sys.executable], []
        programs.append(('windowed', windowed))
    script = 'import sys; sys.stdout.write("out of %s\\n" % sys.argv[1]); sys.stderr.write("err of %s\\n" % sys.argv[1]); sys.exit(7)'
    failures = []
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
    return failures, [name for name, _ in programs]


# A command of the queue tests: appends its name to the log, then waits until its release file exists (when given).
c_QueueCommand = '''import os, sys, time
log, name, release = sys.argv[1], sys.argv[2], sys.argv[3]
with open(log, "a") as file:
    file.write(name + "\\n")
deadline = time.monotonic() + 120
while release and not os.path.exists(release) and time.monotonic() < deadline:
    time.sleep(0.02)
'''


class QueueTest:
    """Starts PerfLock waiters against private locks, each running c_QueueCommand, and ends them all when done."""

    def __init__(self, work, name):
        self.work = os.path.join(work, name)
        self.gpu_directory = os.path.join(self.work, 'GPU')
        self.build_directory = os.path.join(self.work, 'Build')
        os.makedirs(self.gpu_directory)
        os.makedirs(self.build_directory)
        self.log = os.path.join(self.work, 'served.log')
        self.waiters = {}

    def start(self, name, *arguments, release=False, wait=None):
        release_path = os.path.join(self.work, 'release-' + name) if release else ''
        error = open(os.path.join(self.work, name + '.err'), 'wb')
        command = [sys.executable, '-I', os.path.abspath(__file__), '--label', name, '--wait', str(wait if wait else 2),
            '--limit', '2', '--poll-seconds', '0.05', '--lock-directory', self.gpu_directory,
            '--build-lock-directory', self.build_directory] + list(arguments) + [
            '--', sys.executable, '-I', '-c', c_QueueCommand, self.log, name, release_path]
        self.waiters[name] = (subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=error), error)
        return self.waiters[name][0]

    def release(self, name):
        open(os.path.join(self.work, 'release-' + name), 'w').close()

    def queued(self, directory):
        return [ticket['label'] for ticket in list_tickets(directory, time.time())]

    def wait_queued(self, directory, name):
        """Waits until the waiter's ticket is in the queue, so that the next one arrives after it."""
        return wait_until(lambda: name in self.queued(directory))

    def served(self):
        try:
            with open(self.log, encoding='utf-8') as file:
                return file.read().split()
        except OSError:
            return []

    def finish(self):
        """Waits for every waiter (releasing what still waits for its file); returns their exit codes by name."""
        for name in self.waiters:
            self.release(name)
        codes = {}
        for name, (process, error) in self.waiters.items():
            try:
                codes[name] = process.wait(timeout=60)
            except subprocess.TimeoutExpired:
                process.kill()
                codes[name] = process.wait()
            error.close()
        return codes

    def errors(self, name):
        with open(os.path.join(self.work, name + '.err'), 'rb') as file:
            return file.read().decode('utf-8', 'replace')


def wait_until(condition, timeout=60.0):
    deadline = time.monotonic() + timeout
    while not condition():
        if time.monotonic() >= deadline:
            return False
        time.sleep(0.02)
    return True


def hold_gpu_lock(directory):
    """Takes the test's GPU lock in this process, as a holder of the tool's copy without tickets would (the directory is
    the test's own, so nobody else holds it)."""
    handle = open(os.path.join(directory, c_LockFileName), 'a+')
    if not try_lock(handle):
        handle.close()
        raise RuntimeError('the private lock %s is held' % directory)
    return handle


def release_after_polls(holder):
    """Lets every waiter look at the queue again before the holder releases, so that none acts on a queue it read before
    the last waiter queued (or before a promotion)."""
    time.sleep(0.3)
    holder.close()


def check_served(test, failures, case, expected, codes=None):
    codes = test.finish() if codes is None else codes
    if test.served() != expected:
        failures.append('%s: served %s, expected %s (%s)' % (case, test.served(), expected,
            '; '.join('%s: %r' % (name, test.errors(name)) for name in test.waiters)))
    for name, code in codes.items():
        if code != 0:
            failures.append('%s: %s exited %d: %r' % (case, name, code, test.errors(name)))
    for directory in (test.gpu_directory, test.build_directory):
        left = [name for name in os.listdir(directory) if name.startswith(c_TicketPrefix) or name.endswith('.json')]
        if left:
            failures.append('%s: %s stayed in %s' % (case, left, directory))


def selftest_order():
    """The queue's order without processes: classes, arrival, promotion at exactly two hours."""
    failures = []
    hour = 3600.0
    tickets = [
        {'name': 'a', 'arrival': 0.0, 'promote_at': 2 * hour, 'priority': False},
        {'name': 'b', 'arrival': 10.0, 'promote_at': 10.0 + 2 * hour, 'priority': False},
        {'name': 'p', 'arrival': 1.5 * hour, 'promote_at': 3.5 * hour, 'priority': True},
    ]
    def order(now):
        return [ticket['name'] for ticket in sorted(tickets, key=lambda ticket: ticket_order(ticket, now))]
    if order(2 * hour - 1.0) != ['p', 'a', 'b']:
        failures.append('order: a priority ticket did not come first before the promotion: %s' % order(2 * hour - 1.0))
    if order(2 * hour) != ['a', 'p', 'b']:
        failures.append('order: the ticket waiting two hours was not promoted before a later priority one: %s' % order(2 * hour))
    if order(2 * hour + 10.0) != ['a', 'b', 'p']:
        failures.append('order: promoted tickets did not keep their arrival order: %s' % order(2 * hour + 10.0))
    return failures


def selftest_queue(work):
    """The queue with real processes, under private locks and short polls."""
    failures = selftest_order()

    # Three waiters are served in the order they arrived, while a holder without a ticket keeps the lock.
    test = QueueTest(work, 'Arrival')
    holder = hold_gpu_lock(test.gpu_directory)
    for name in ('first', 'second', 'third'):
        test.start(name)
        if not test.wait_queued(test.gpu_directory, name):
            failures.append('arrival: %s never queued: %r' % (name, test.errors(name)))
    if test.served():
        failures.append('arrival: %s ran while another process held the lock' % test.served())
    release_after_polls(holder)
    check_served(test, failures, 'arrival', ['first', 'second', 'third'])

    # A priority waiter goes before a normal one that arrived earlier.
    test = QueueTest(work, 'Priority')
    holder = hold_gpu_lock(test.gpu_directory)
    test.start('normal')
    test.wait_queued(test.gpu_directory, 'normal')
    test.start('priority', '--priority')
    test.wait_queued(test.gpu_directory, 'priority')
    release_after_polls(holder)
    check_served(test, failures, 'priority', ['priority', 'normal'])

    # A normal waiter that has waited its promotion time (two hours, here 1.2 seconds) goes before a later priority one.
    test = QueueTest(work, 'Promotion')
    holder = hold_gpu_lock(test.gpu_directory)
    test.start('patient', '--promote-minutes', '0.02')
    test.wait_queued(test.gpu_directory, 'patient')
    test.start('priority', '--priority')
    test.wait_queued(test.gpu_directory, 'priority')
    if test.queued(test.gpu_directory)[:1] != ['priority']:
        failures.append('promotion: the priority ticket was not first before the promotion: %s' % test.queued(test.gpu_directory))
    if not wait_until(lambda: test.queued(test.gpu_directory)[:1] == ['patient'], timeout=30):
        failures.append('promotion: the patient ticket never came first: %s' % test.queued(test.gpu_directory))
    release_after_polls(holder)
    check_served(test, failures, 'promotion', ['patient', 'priority'])

    # The ticket of a waiter that was killed (it removed nothing) is skipped and removed.
    test = QueueTest(work, 'Dead')
    holder = hold_gpu_lock(test.gpu_directory)
    dead = test.start('dead')
    test.wait_queued(test.gpu_directory, 'dead')
    dead.kill()
    dead.wait()
    test.waiters.pop('dead')[1].close()
    if not any(name.startswith(c_TicketPrefix) for name in os.listdir(test.gpu_directory)):
        failures.append('dead: the killed waiter left no ticket, so the case tests nothing')
    test.start('alive')
    test.wait_queued(test.gpu_directory, 'alive')
    release_after_polls(holder)
    check_served(test, failures, 'dead ticket', ['alive'])

    # A waiter whose --wait runs out exits 75 and leaves no ticket.
    test = QueueTest(work, 'Timeout')
    holder = hold_gpu_lock(test.gpu_directory)
    impatient = test.start('impatient', wait=0.01)
    code = impatient.wait(timeout=60)
    holder.close()
    if code != c_ExitNotAcquired or 'not acquired within' not in test.errors('impatient'):
        failures.append('timeout: exit code %d, expected %d: %r' % (code, c_ExitNotAcquired, test.errors('impatient')))
    check_served(test, failures, 'timeout', [], codes={})

    # A fifth build waits until one of four ends, and --status lists it.
    test = QueueTest(work, 'Builds')
    for index in range(1, 5):
        test.start('build%d' % index, '--kind', 'build', release=True)
        if not wait_until(lambda: len(test.served()) == index):
            failures.append('builds: build%d did not start beside %s: %r' % (index, test.served(), test.errors('build%d' % index)))
    test.start('build5', '--kind', 'build', release=True)
    test.wait_queued(test.build_directory, 'build5')
    time.sleep(0.5)  # Ten polls of the fifth build: it must still wait
    if 'build5' in test.served():
        failures.append('builds: a fifth build ran beside four')
    status = subprocess.run([sys.executable, '-I', os.path.abspath(__file__), '--status', '--lock-directory', test.gpu_directory,
        '--build-lock-directory', test.build_directory], stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
    printed = status.stdout.decode('utf-8', 'replace')
    if status.returncode != 0 or 'GPU lock' not in printed or '4 of 4 held' not in printed or '1. build5 (' not in printed:
        failures.append('status: exit code %d, printed %r' % (status.returncode, printed))
    test.release('build2')
    if not wait_until(lambda: 'build5' in test.served()):
        failures.append('builds: the fifth build did not start when one of four ended')
    check_served(test, failures, 'builds', ['build1', 'build2', 'build3', 'build4', 'build5'])

    # --slots-all waits for every slot, and builders that arrive after it wait for it although slots are free.
    test = QueueTest(work, 'SlotsAll')
    test.start('build', '--kind', 'build', '--slots', '2', release=True)
    wait_until(lambda: test.served() == ['build'])
    test.start('perf', '--kind', 'build', '--slots', '2', '--slots-all')
    test.wait_queued(test.build_directory, 'perf')
    test.start('later', '--kind', 'build', '--slots', '2')
    test.wait_queued(test.build_directory, 'later')
    time.sleep(0.5)
    if test.served() != ['build']:
        failures.append('slots-all: %s ran while a build held one of two slots' % test.served()[1:])
    test.release('build')
    check_served(test, failures, 'slots-all', ['build', 'perf', 'later'])
    return failures


def selftest():
    work = tempfile.mkdtemp(prefix='PerfLockSelftest')
    try:
        failures, programs = selftest_streams(work)
        failures += selftest_queue(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    for failure in failures:
        print('selftest: ' + failure, file=sys.stderr)
    print('selftest: %s' % ('failed' if failures else 'passed (%s; the queue)' % ', '.join(programs)))
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description='Runs a command under the perf lock or a build slot of the user\'s temporary directory.')
    parser.add_argument('--label', help='who measures or builds (an agent\'s stream key, a person\'s name)')
    parser.add_argument('--kind', choices=['gpu', 'build'], default='gpu',
        help='gpu: the perf lock, one holder (default); build: one of the build semaphore\'s slots')
    parser.add_argument('--priority', action='store_true', help='wait in the priority class (the GI lane, the lander)')
    parser.add_argument('--slots', type=int, help='slots of the build semaphore (default %d)' % c_DefaultBuildSlots)
    parser.add_argument('--slots-all', action='store_true', help='take every build slot (no build runs beside the command)')
    parser.add_argument('--wait', type=float, default=30.0, help='minutes to wait for the lock (default 30)')
    parser.add_argument('--limit', type=float, default=25.0, help='minutes the command may run (default 25)')
    parser.add_argument('--status', action='store_true', help='print the holders and queues of both locks and exit')
    parser.add_argument('--lock-directory', default=c_LockDirectory,
        help='the perf lock\'s directory (default: StrataPerfLock in the user\'s temporary directory, which every measurement shares)')
    parser.add_argument('--build-lock-directory', default=c_BuildLockDirectory,
        help='the build semaphore\'s directory (default: StrataBuildLock in the user\'s temporary directory)')
    parser.add_argument('--poll-seconds', type=float, default=c_DefaultPollSeconds,
        help='seconds between looks at the queue while waiting (default %g)' % c_DefaultPollSeconds)
    parser.add_argument('--promote-minutes', type=float, default=c_DefaultPromoteMinutes,
        help='minutes after which a normal ticket counts as priority (default %g)' % c_DefaultPromoteMinutes)
    parser.add_argument('--selftest', action='store_true', help='check the standard streams, the exit codes and the queue')
    parser.add_argument('command', nargs=argparse.REMAINDER, help='-- <command> [arguments...]')
    options = parser.parse_args()

    if options.selftest:
        return selftest()
    if options.slots is not None and options.slots < 1:
        parser.print_usage(sys.stderr)
        print('PerfLock.py: --slots must be at least 1', file=sys.stderr)
        return 2
    if options.kind != 'build' and not options.status and (options.slots is not None or options.slots_all):
        parser.print_usage(sys.stderr)
        print('PerfLock.py: --slots and --slots-all need --kind build', file=sys.stderr)
        return 2
    if options.poll_seconds <= 0 or options.promote_minutes < 0:
        parser.print_usage(sys.stderr)
        print('PerfLock.py: --poll-seconds must be positive and --promote-minutes not negative', file=sys.stderr)
        return 2
    options.slots = c_DefaultBuildSlots if options.slots is None else options.slots
    if options.status:
        print_status(options)
        return 0
    command = options.command[1:] if options.command[:1] == ['--'] else options.command
    if not command or not options.label:
        parser.print_usage(sys.stderr)
        print('PerfLock.py: --label and a command after -- are required', file=sys.stderr)
        return 2
    return run_locked(options, command)


if __name__ == '__main__':
    sys.exit(main())
