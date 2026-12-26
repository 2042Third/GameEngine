#!/usr/bin/env python3
"""Runs a command while it holds the perf lock or a build slot, so that the measurements of agents run by one user on a
machine never overlap and no more builds run at once than the machine's memory holds: interleaved A/Bs run under the
lock (the method of wave 4's plan, Docs/Plans/Wave4/mac.md, "Perf on the Mac", in git history at fd7e1489). The locks
live in the user's temporary directory: every process that shares them must see the same one (TMPDIR on Linux and macOS,
TEMP on Windows), and every agent calls the main checkout's copy of this file, so that all follow one queue.

    python Tools/PerfLock.py --label <who> [--priority] -- <command> [arguments...]
    python Tools/PerfLock.py --kind build --label <who> [--priority] [--slots-all] [--normal-cpu-priority]
        -- <command> [arguments...]
    python Tools/PerfLock.py --status
    python Tools/PerfLock.py --selftest

Two kinds of lock:
- `--kind gpu` (the default): one holder at a time, for GPU tests, timed runs, captures and windowed programs. Its lock
  is a file in StrataPerfLock, locked with the operating system's file locks (fcntl on Linux and macOS, msvcrt on
  Windows), so it is released whenever its holder ends, also when it crashes. A holder file beside it names who holds
  it, since when and what runs, for --status. Copies of this tool without tickets lock the same file, so they and this
  one never hold it together (they only compete outside the queue).
- `--kind build`: a semaphore of four slots in StrataBuildLock, one locked file a slot, for every build. --slots-all
  takes every slot (a perf hour with no build beside it). --slots changes the count only of a private semaphore
  (--build-lock-directory), so that every caller of the shared one counts four. A build runs at a CPU priority below
  normal, with every compiler it starts, so that whoever uses the machine meanwhile (a game, an editor) goes first, and
  MSBuild compiles in nodes of its own instead of idle ones, which keep the priority they were started at;
  --normal-cpu-priority turns that off, and --slots-all, which is for timed runs, runs at the normal priority.

Waiters are served fairly: each writes a ticket (arrival time, pid, label, class) into the lock's directory and keeps
it locked while it lives; only the first live ticket tries to take the lock. Tickets with --priority (the GI lane, the
lander) come before the others; within a class tickets go by arrival; a normal ticket that has waited an hour counts as
priority (it then goes by its arrival among them), so nobody starves: a waiter with a --wait longer than an hour (the
documented GPU and build commands) is served before every priority ticket that arrives after its promotion. The tickets
of processes that ended without removing theirs (their file lock is free) are skipped and removed.

- Waits up to --wait minutes (30 by default), then exits 75 without running the command.
- Ends the command after --limit minutes (25 by default) and exits 124; otherwise exits with the command's exit code.
- The command never outlives the lock it runs under: it runs in a process group of its own (Linux, macOS) or a job
  object (Windows), which is ended whole when it runs out of time or the lock is interrupted. If this process is killed
  without a chance to clean up, Windows ends the job with it, and on Linux and macOS the command keeps the lock (it holds
  the lock's descriptor) until it ends. After a GPU command ends, what it left running is ended too, so nothing it
  started measures afterwards; after a build on Windows it stays (the PDB server and, of a build at the normal
  priority, MSBuild's nodes, which later builds share).
- Prints a line to stderr when it has to wait and whenever its place in the queue changes, naming the holders and how
  many tickets are ahead, and when it starts the command.
- Gives the command its own standard streams, also to a windowed program on Windows (StrataEditor, StrataRuntime), which
  Windows would otherwise start without any: `PerfLock.py ... -- StrataEditor --version > file` writes the line.
- --status lists both locks: their holders and the tickets waiting, in the order they will be served.
- --lock-directory and --build-lock-directory use other locks than the user's (the self-test's private ones);
  --poll-seconds and --promote-minutes change the timing (the self-test's short waits); --selftest checks the streams
  and the exit codes with a console and, on Windows, a windowed Python (pythonw beside the interpreter), the CPU
  priorities of commands and what they start, and the queue's order, under private locks.

Exit codes: the command's, 75 when the lock was not acquired in time (or no ticket could be written), 124 when the
command ran out of time, 130 when it was interrupted, 2 for usage errors. Only the standard library is used.
"""

import argparse
import io
import json
import os
import re
import secrets
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

if os.name == 'nt':
    import ctypes
    import msvcrt
    from ctypes import wintypes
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
# Below the documented waits (--wait 120 for GPU runs, 240 for builds), so that a normal waiter is promoted while it
# still waits; at the end of its wait it would only give up and queue again at the back.
c_DefaultPromoteMinutes = 60.0
# How much a build yields to other programs where there are nice levels (Linux, macOS): nice's own default.
c_BuildNiceLevel = 10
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


class InterruptGuard:
    """Holds back the interrupts run_locked turns into KeyboardInterrupt (interrupt() below) while a ticket file is made,
    written again or removed, and raises the one that came at the end of the block. An interrupt inside Ticket's creation
    would otherwise leave its file behind: raised after the file exists but before the caller holds the ticket, nothing
    removes it. Blocks nest; the interrupt is raised when the outermost one ends without an exception of its own."""
    s_Depth = 0
    s_Pending = False

    def __enter__(self):
        InterruptGuard.s_Depth += 1
        return self

    def __exit__(self, exception_type, exception, traceback):
        InterruptGuard.s_Depth -= 1
        if InterruptGuard.s_Depth == 0 and InterruptGuard.s_Pending:
            InterruptGuard.s_Pending = False
            if exception_type is None:
                raise KeyboardInterrupt
        return False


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


# Windows job objects ---------------------------------------------------------------------------------------------------

if os.name == 'nt':
    class JobBasicLimits(ctypes.Structure):
        _fields_ = [('PerProcessUserTimeLimit', ctypes.c_int64), ('PerJobUserTimeLimit', ctypes.c_int64),
            ('LimitFlags', wintypes.DWORD), ('MinimumWorkingSetSize', ctypes.c_size_t),
            ('MaximumWorkingSetSize', ctypes.c_size_t), ('ActiveProcessLimit', wintypes.DWORD),
            ('Affinity', ctypes.c_size_t), ('PriorityClass', wintypes.DWORD), ('SchedulingClass', wintypes.DWORD)]

    class IOCounters(ctypes.Structure):
        _fields_ = [(name, ctypes.c_uint64) for name in ('ReadOperationCount', 'WriteOperationCount',
            'OtherOperationCount', 'ReadTransferCount', 'WriteTransferCount', 'OtherTransferCount')]

    class JobExtendedLimits(ctypes.Structure):
        _fields_ = [('BasicLimitInformation', JobBasicLimits), ('IoInfo', IOCounters),
            ('ProcessMemoryLimit', ctypes.c_size_t), ('JobMemoryLimit', ctypes.c_size_t),
            ('PeakProcessMemoryUsed', ctypes.c_size_t), ('PeakJobMemoryUsed', ctypes.c_size_t)]

    class ThreadEntry(ctypes.Structure):
        _fields_ = [('dwSize', wintypes.DWORD), ('cntUsage', wintypes.DWORD), ('th32ThreadID', wintypes.DWORD),
            ('th32OwnerProcessID', wintypes.DWORD), ('tpBasePri', wintypes.LONG), ('tpDeltaPri', wintypes.LONG),
            ('dwFlags', wintypes.DWORD)]

    c_Kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)
    c_Kernel32.CreateJobObjectW.argtypes = [wintypes.LPVOID, wintypes.LPCWSTR]
    c_Kernel32.CreateJobObjectW.restype = wintypes.HANDLE
    c_Kernel32.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, wintypes.LPVOID, wintypes.DWORD]
    c_Kernel32.SetInformationJobObject.restype = wintypes.BOOL
    c_Kernel32.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
    c_Kernel32.AssignProcessToJobObject.restype = wintypes.BOOL
    c_Kernel32.TerminateJobObject.argtypes = [wintypes.HANDLE, wintypes.UINT]
    c_Kernel32.TerminateJobObject.restype = wintypes.BOOL
    c_Kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    c_Kernel32.OpenProcess.restype = wintypes.HANDLE
    c_Kernel32.OpenThread.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    c_Kernel32.OpenThread.restype = wintypes.HANDLE
    c_Kernel32.ResumeThread.argtypes = [wintypes.HANDLE]
    c_Kernel32.ResumeThread.restype = wintypes.DWORD
    c_Kernel32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
    c_Kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    c_Kernel32.Thread32First.argtypes = [wintypes.HANDLE, ctypes.POINTER(ThreadEntry)]
    c_Kernel32.Thread32First.restype = wintypes.BOOL
    c_Kernel32.Thread32Next.argtypes = [wintypes.HANDLE, ctypes.POINTER(ThreadEntry)]
    c_Kernel32.Thread32Next.restype = wintypes.BOOL
    c_Kernel32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    c_Kernel32.WaitForSingleObject.restype = wintypes.DWORD
    c_Kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    c_Kernel32.CloseHandle.restype = wintypes.BOOL

    c_JobObjectExtendedLimitInformation = 9
    c_JobLimitKillOnJobClose = 0x2000
    c_ProcessTerminate = 0x0001
    c_ProcessSetQuota = 0x0100
    c_Synchronize = 0x00100000
    c_ThreadSuspendResume = 0x0002
    c_SnapshotThreads = 0x00000004
    c_InvalidHandle = wintypes.HANDLE(-1).value
    c_WaitTimeout = 0x102
    c_CreateSuspended = 0x00000004

    def windows_error(what):
        return OSError('%s failed: %s' % (what, ctypes.FormatError(ctypes.get_last_error()).strip()))

    class CommandJob:
        """A job object holding the command and everything it starts (children join their parent's job). It ends them all
        when its last handle closes, which this process holds alone (the handle is not inheritable): also when this
        process is killed without running any code, so a command never runs on after the lock it holds was freed."""

        def __init__(self):
            self.handle = c_Kernel32.CreateJobObjectW(None, None)
            if not self.handle:
                raise windows_error('CreateJobObject')
            if not self.set_kill_on_close(True):
                error = windows_error('SetInformationJobObject')
                c_Kernel32.CloseHandle(self.handle)
                self.handle = None
                raise error

        def set_kill_on_close(self, kill):
            limits = JobExtendedLimits()
            limits.BasicLimitInformation.LimitFlags = c_JobLimitKillOnJobClose if kill else 0
            return bool(c_Kernel32.SetInformationJobObject(self.handle, c_JobObjectExtendedLimitInformation,
                ctypes.byref(limits), ctypes.sizeof(limits)))

        def assign(self, pid):
            process = c_Kernel32.OpenProcess(c_ProcessSetQuota | c_ProcessTerminate, False, pid)
            if not process:
                raise windows_error('OpenProcess')
            try:
                if not c_Kernel32.AssignProcessToJobObject(self.handle, process):
                    raise windows_error('AssignProcessToJobObject')
            finally:
                c_Kernel32.CloseHandle(process)

        def terminate(self):
            """Ends every process of the job (the command and what it left running)."""
            if self.handle:
                c_Kernel32.TerminateJobObject(self.handle, 1)

        def close(self, end_processes):
            """Closes the job; what still runs in it is ended only when asked (else it runs on, outside any lock)."""
            if not self.handle:
                return
            if end_processes:
                self.terminate()
            elif not self.set_kill_on_close(False):
                print('PerfLock: %s; what the command left running is ended' % windows_error('SetInformationJobObject'),
                    file=sys.stderr)
            c_Kernel32.CloseHandle(self.handle)
            self.handle = None

    def resume_process(pid):
        """Resumes the threads of a process started suspended (it has its first thread only)."""
        snapshot = c_Kernel32.CreateToolhelp32Snapshot(c_SnapshotThreads, 0)
        if snapshot == c_InvalidHandle or not snapshot:
            raise windows_error('CreateToolhelp32Snapshot')
        resumed = 0
        try:
            entry = ThreadEntry()
            entry.dwSize = ctypes.sizeof(entry)
            found = c_Kernel32.Thread32First(snapshot, ctypes.byref(entry))
            while found:
                if entry.th32OwnerProcessID == pid:
                    thread = c_Kernel32.OpenThread(c_ThreadSuspendResume, False, entry.th32ThreadID)
                    if not thread:
                        raise windows_error('OpenThread')
                    try:
                        if c_Kernel32.ResumeThread(thread) == 0xFFFFFFFF:
                            raise windows_error('ResumeThread')
                        resumed += 1
                    finally:
                        c_Kernel32.CloseHandle(thread)
                found = c_Kernel32.Thread32Next(snapshot, ctypes.byref(entry))
        finally:
            c_Kernel32.CloseHandle(snapshot)
        if resumed == 0:
            raise OSError('no thread of process %d was found to resume' % pid)


def process_alive(pid):
    """Whether the process runs (the self-test's checks of what a killed holder leaves)."""
    if os.name == 'nt':
        handle = c_Kernel32.OpenProcess(c_Synchronize, False, pid)
        if not handle:
            return False
        try:
            return c_Kernel32.WaitForSingleObject(handle, 0) == c_WaitTimeout
        finally:
            c_Kernel32.CloseHandle(handle)
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


# Running a command -----------------------------------------------------------------------------------------------------

class RunningCommand:
    """The command, started in a process group of its own (POSIX) or a job object (Windows), so that it can be ended
    with everything it starts, and so that it never outlives the lock (see CommandJob; on POSIX it holds the lock's
    descriptors, `keep`, so that its lock stays taken while it runs whatever happens to this process). With `yields` it
    and what it starts run at a CPU priority below normal, and MSBuild compiles in nodes the command starts and ends:
    idle ones another build left, which it takes over by default, keep the priority they were started at."""

    def __init__(self, command, keep, yields=False):
        self.job = None
        if os.name != 'nt':
            self.process = subprocess.Popen(command, start_new_session=True, pass_fds=keep,
                preexec_fn=(lambda: os.nice(c_BuildNiceLevel)) if yields else None)
            return
        # Children inherit a class below normal. The normal one is given too, for a PerfLock started below it: what is timed
        # must not inherit that.
        priority_class = subprocess.BELOW_NORMAL_PRIORITY_CLASS if yields else subprocess.NORMAL_PRIORITY_CLASS
        try:
            self.job = CommandJob()
        except OSError as error:
            print('PerfLock: %s; the command is not tied to the lock' % error, file=sys.stderr)
        # Windows hands a console program this process's standard handles by itself, but a windowed (GUI-subsystem) one
        # only those passed explicitly: without them StrataEditor --version would print nowhere. The command starts
        # suspended, so that it starts nothing before it is in the job.
        flags = subprocess.CREATE_NEW_PROCESS_GROUP | priority_class | (c_CreateSuspended if self.job else 0)
        environment = dict(os.environ, MSBUILDDISABLENODEREUSE='1') if yields else None
        try:
            self.process = subprocess.Popen(command, stdin=standard_stream(0), stdout=standard_stream(1),
                stderr=standard_stream(2), creationflags=flags, env=environment)
        except OSError:
            self.close_job(end_processes=True)
            raise
        if not self.job:
            return
        try:
            self.job.assign(self.process.pid)
        except OSError as error:
            print('PerfLock: %s; the command is not tied to the lock' % error, file=sys.stderr)
            self.close_job(end_processes=False)
        try:
            resume_process(self.process.pid)
        except OSError:
            self.process.kill()
            self.process.wait()
            self.close_job(end_processes=True)
            raise

    def close_job(self, end_processes):
        if self.job:
            self.job.close(end_processes)
            self.job = None

    def end(self, everything):
        """Ends the command and every process it started. A finished build keeps what it left running on Windows when
        `everything` is False (servers later builds share)."""
        if os.name == 'nt':
            if self.job:
                self.close_job(end_processes=everything or self.process.poll() is None)
            elif self.process.poll() is None:
                subprocess.run(['taskkill', '/T', '/F', '/PID', str(self.process.pid)], stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL)
        else:
            try:
                os.killpg(self.process.pid, signal.SIGKILL)
            except (ProcessLookupError, PermissionError):
                pass
        self.process.wait()


def read_json(path):
    try:
        with open(path, encoding='utf-8') as file:
            return json.load(file)
    except (OSError, ValueError):
        return None


def read_holder(directory):
    return read_json(os.path.join(directory, c_HolderFileName))


def describe(holder):
    if not isinstance(holder, dict):
        return 'unknown holder'
    started = time.strftime('%H:%M:%S', time.localtime(holder.get('started', 0)))
    if holder.get('waiting'):
        return '%s (pid %s, keeps it since %s while it waits for every slot)' % (holder.get('label', '?'),
            holder.get('pid', '?'), started)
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
    """The live tickets of the directory in the order they are served, or None when the directory cannot be read;
    removes dead ones. The caller's own ticket is taken as it is (it holds the ticket's lock, so probing it would only
    show it held)."""
    tickets = []
    try:
        names = os.listdir(directory)
    except OSError:
        return None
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
        self.directory = directory
        self.data = data
        self.handle = None
        self.create()

    def create(self):
        self.name = '%s%020d-%d-%s%s' % (c_TicketPrefix, time.time_ns(), os.getpid(), secrets.token_hex(4), c_TicketSuffix)
        self.path = os.path.join(self.directory, self.name)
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
            self.handle.write(json.dumps(self.data).encode('utf-8'))
            self.handle.flush()
        except OSError:
            self.handle.close()
            self.handle = None
            remove_quietly(self.path, attempts=20)
            raise

    def renew(self):
        """Writes the ticket again after its file was removed by someone else (a cleaner of the temporary directory on
        POSIX; Windows removes no open file), keeping its arrival and so its place. False when that failed."""
        with InterruptGuard():
            self.leave()
            try:
                self.create()
                return True
            except OSError as error:
                print('PerfLock: cannot write the ticket again: %s' % error, file=sys.stderr)
                return False

    def leave(self):
        """Removes the ticket (more than once does nothing). POSIX removes it while it is locked, so no waiter sees it
        free; Windows cannot remove an open file, so it is unlocked and closed first."""
        with InterruptGuard():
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


def ticket_data(options, command, arrival):
    """What a waiter's ticket records: who, when it arrived and is promoted, its class and what it will run."""
    return {'label': options.label, 'pid': os.getpid(), 'arrival': arrival,
        'promote_at': arrival + options.promote_minutes * 60.0, 'priority': bool(options.priority), 'kind': options.kind,
        'command': command}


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

    def yield_partial(self):
        """Nothing to give back: the lock is taken whole or not at all."""

    def describe_holders(self):
        return describe(read_holder(self.directory))

    def write_holder(self, holder):
        with open(os.path.join(self.directory, c_HolderFileName), 'w', encoding='utf-8') as file:
            json.dump(holder, file)

    def descriptors(self):
        return [self.handle.fileno()]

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
    those it has while it waits for the rest as long as it is first in the queue (no other builder takes them then), and
    giving them back when another ticket comes first (a priority or promoted one), so that two never block each other."""

    def __init__(self, directory, count, take_all, label):
        self.directory = directory
        self.count = count
        self.take_all = take_all
        self.label = label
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
                self.write_slot_holder(index, {'label': self.label, 'pid': os.getpid(), 'started': time.time(), 'waiting': True})
            else:
                handle.close()
        return len(self.held) == self.count

    def yield_partial(self):
        if self.held and len(self.held) < self.count:
            self.release()

    def describe_holders(self):
        """The slots other processes hold now (free ones are not holders)."""
        held = [index for index in range(self.count) if index not in self.held and is_file_locked(slot_lock_path(self.directory, index))]
        return '%d of %d slots: %s' % (len(held), self.count,
            '; '.join(describe(read_json(slot_holder_path(self.directory, index))) for index in held) or 'none')

    def write_slot_holder(self, index, holder):
        """The holder file is for --status only: a slot is held by its lock, so failing to write it changes nothing."""
        try:
            with open(slot_holder_path(self.directory, index), 'w', encoding='utf-8') as file:
                json.dump(dict(holder, slot=index), file)
        except OSError as error:
            print('PerfLock: cannot write the holder of slot %d: %s' % (index, error), file=sys.stderr)

    def write_holder(self, holder):
        for index in self.held:
            self.write_slot_holder(index, holder)

    def descriptors(self):
        return [handle.fileno() for handle in self.held.values()]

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
    announced = None
    while True:
        now = time.time()
        tickets = list_tickets(directory, now, own=ticket)
        position = None  # Not known: the queue could not be read, or the ticket was written again
        if tickets is not None:
            position = next((index for index, entry in enumerate(tickets) if entry['name'] == ticket.name), None)
            if position is None:
                print('PerfLock: the ticket %s was removed; writing it again' % ticket.name, file=sys.stderr)
                ticket.renew()
        if position == 0 and resource.try_acquire():
            return True
        if position != 0:
            resource.yield_partial()
        if time.monotonic() >= deadline:
            print('PerfLock: not acquired within %g minutes, held by %s' % (options.wait, resource.describe_holders()), file=sys.stderr)
            if not options.priority and options.wait <= options.promote_minutes:
                print('PerfLock: a normal ticket is promoted after %g minutes; a --wait longer than that is served before '
                    'later priority tickets' % options.promote_minutes, file=sys.stderr)
            return False
        if position is not None and position != announced:
            print('PerfLock: waiting for %s; %d ahead in the queue' % (resource.describe_holders(), position), file=sys.stderr)
            sys.stderr.flush()
            announced = position
        time.sleep(options.poll_seconds)


def interrupt(signum, frame):
    if InterruptGuard.s_Depth > 0:
        InterruptGuard.s_Pending = True
        return
    raise KeyboardInterrupt


def yields_cpu(options):
    """Whether the command runs below the normal CPU priority: builds do, unless asked not to. Commands that are timed
    never do: the GPU lock's and those that take every build slot."""
    return options.kind == 'build' and not options.slots_all and not options.normal_cpu_priority


def run_command(options, command, resource):
    print('PerfLock: %s runs %s' % (options.label, ' '.join(command)), file=sys.stderr)
    # What this process printed comes before the command's output in a file both write to.
    sys.stderr.flush()
    sys.stdout.flush()
    try:
        running = RunningCommand(command, resource.descriptors(), yields_cpu(options))
    except OSError as error:
        print('PerfLock: cannot run %s: %s' % (command[0], error), file=sys.stderr)
        return 2
    # The command's group no longer gets the terminal's Ctrl+C: an interrupt or termination of the lock ends it.
    try:
        code = running.process.wait(timeout=options.limit * 60.0)
        running.end(everything=options.kind == 'gpu')  # What a GPU command left running is ended too
        return code
    except subprocess.TimeoutExpired:
        running.end(everything=True)
        print('PerfLock: the command ran longer than %g minutes and was ended' % options.limit, file=sys.stderr)
        return c_ExitTimedOut
    except KeyboardInterrupt:
        running.end(everything=True)
        print('PerfLock: interrupted; the command was ended', file=sys.stderr)
        return c_ExitInterrupted


def run_locked(options, command):
    """Queues, waits for the lock and runs the command under it. Ctrl+C, Ctrl+Break (Windows) and SIGTERM (POSIX) end the
    wait or the command, and the ticket and the lock are given back."""
    signals = [signal.SIGINT, signal.SIGBREAK if os.name == 'nt' else signal.SIGTERM]
    previous = {number: signal.signal(number, interrupt) for number in signals}
    resource = None
    ticket = None
    try:
        if options.kind == 'build':
            directory = options.build_lock_directory
        else:
            directory = options.lock_directory
        try:
            os.makedirs(directory, exist_ok=True)
            if options.kind == 'build':
                resource = BuildSlots(directory, options.slots, options.slots_all, options.label)
            else:
                resource = GPULock(directory)
            # The guard's interrupt comes once `ticket` holds the file, so the finally below removes it.
            with InterruptGuard():
                ticket = Ticket(directory, ticket_data(options, command, time.time()))
        except OSError as error:
            print('PerfLock: cannot queue in %s: %s' % (directory, error), file=sys.stderr)
            return c_ExitNotAcquired
        try:
            acquired = wait_for_turn(options, directory, resource, ticket)
        finally:
            ticket.leave()
        if not acquired:
            return c_ExitNotAcquired
        holder = {'label': options.label, 'pid': os.getpid(), 'started': time.time(), 'command': command,
            'priority': bool(options.priority)}
        try:
            resource.write_holder(holder)
        except OSError as error:
            print('PerfLock: cannot write the holder file (only --status reads it): %s' % error, file=sys.stderr)
        return run_command(options, command, resource)
    except KeyboardInterrupt:
        print('PerfLock: interrupted before the command ran', file=sys.stderr)
        return c_ExitInterrupted
    finally:
        if ticket is not None:
            ticket.leave()
        if resource is not None:
            resource.release()
        for number, handler in previous.items():
            signal.signal(number, handler)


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
    if tickets is None:
        print('  queue: the directory cannot be read')
        return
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
        if 'not tied to the lock' in errors:
            failures.append('%s: the command ran outside a job: %r' % (name, errors))
        if os.path.exists(os.path.join(work, 'Lock', c_HolderFileName)):
            failures.append('%s: the holder file stayed after the run' % name)
    return failures, [name for name, _ in programs]


# A command of the queue tests: writes its pid beside the log, appends its name to the log, then waits until its release
# file exists (when given).
c_QueueCommand = '''import os, sys, time
log, name, release = sys.argv[1], sys.argv[2], sys.argv[3]
with open(os.path.join(os.path.dirname(log), name + ".pid"), "w") as file:
    file.write(str(os.getpid()))
with open(log, "a") as file:
    file.write(name + "\\n")
deadline = time.monotonic() + 120
while release and not os.path.exists(release) and time.monotonic() < deadline:
    time.sleep(0.02)
'''

# A command that starts a process which outlives it, writes that process's pid to the file it is given, and ends.
c_LeavingCommand = '''import subprocess, sys
child = subprocess.Popen([sys.executable, "-I", "-c", "import time; time.sleep(60)"])
with open(sys.argv[1], "w") as file:
    file.write(str(child.pid))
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
        return [ticket['label'] for ticket in list_tickets(directory, time.time()) or []]

    def wait_queued(self, directory, name):
        """Waits until the waiter's ticket is in the queue, so that the next one arrives after it."""
        return wait_until(lambda: name in self.queued(directory))

    def served(self):
        try:
            with open(self.log, encoding='utf-8') as file:
                return file.read().split()
        except OSError:
            return []

    def command_pid(self, name):
        """The pid of the waiter's command, once it started (None before)."""
        try:
            with open(os.path.join(self.work, name + '.pid'), encoding='utf-8') as file:
                return int(file.read())
        except (OSError, ValueError):
            return None

    def status(self, *arguments):
        """What --status prints about the test's locks."""
        result = subprocess.run([sys.executable, '-I', os.path.abspath(__file__), '--status', '--lock-directory',
            self.gpu_directory, '--build-lock-directory', self.build_directory] + list(arguments),
            stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
        return result.returncode, result.stdout.decode('utf-8', 'replace').replace('\r\n', '\n')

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


def make_parser():
    parser = argparse.ArgumentParser(description='Runs a command under the perf lock or a build slot of the user\'s temporary directory.')
    parser.add_argument('--label', help='who measures or builds (an agent\'s stream key, a person\'s name)')
    parser.add_argument('--kind', choices=['gpu', 'build'], default='gpu',
        help='gpu: the perf lock, one holder (default); build: one of the build semaphore\'s slots')
    parser.add_argument('--priority', action='store_true', help='wait in the priority class (the GI lane, the lander)')
    parser.add_argument('--slots', type=int,
        help='slots of a private build semaphore, with --build-lock-directory (the shared one has %d)' % c_DefaultBuildSlots)
    parser.add_argument('--slots-all', action='store_true', help='take every build slot (no build runs beside the command)')
    parser.add_argument('--normal-cpu-priority', action='store_true',
        help='run a build at the normal CPU priority instead of below it (it then takes time from what else runs)')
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
    parser.add_argument('--selftest', action='store_true', help='check the standard streams, the exit codes, the CPU priorities and the queue')
    parser.add_argument('command', nargs=argparse.REMAINDER, help='-- <command> [arguments...]')
    return parser


def same_directory(first, second):
    return os.path.normcase(os.path.abspath(first)) == os.path.normcase(os.path.abspath(second))


def check_options(options):
    """The usage error of the options, or None; fills in the slot count and the command."""
    if options.slots is not None and options.slots < 1:
        return '--slots must be at least 1'
    if options.kind != 'build' and not options.status and (options.slots is not None or options.slots_all):
        return '--slots and --slots-all need --kind build'
    if options.kind != 'build' and options.normal_cpu_priority:
        return '--normal-cpu-priority needs --kind build (the GPU lock\'s commands run at the normal priority)'
    if options.slots is not None and same_directory(options.build_lock_directory, c_BuildLockDirectory):
        # Every caller of the shared semaphore must count the same slots, or a fifth build would run beside four.
        return '--slots changes the count of a private semaphore only (--build-lock-directory); the shared one has %d' % c_DefaultBuildSlots
    if options.poll_seconds <= 0 or options.promote_minutes < 0:
        return '--poll-seconds must be positive and --promote-minutes not negative'
    options.slots = c_DefaultBuildSlots if options.slots is None else options.slots
    options.command = options.command[1:] if options.command[:1] == ['--'] else options.command
    if not options.status and (not options.command or not options.label):
        return '--label and a command after -- are required'
    return None


def selftest_order():
    """The queue's order without processes: the default promotion time of a ticket made from the default options, the
    classes, arrival, and promotion at exactly an hour and not a second before."""
    failures = []
    options = make_parser().parse_args(['--label', 'order', '--', 'command'])
    problem = check_options(options)
    if problem:
        return ['order: the default options are refused: %s' % problem]
    hour = 3600.0
    first = dict(ticket_data(options, options.command, 0.0), name='a')
    if first['promote_at'] - first['arrival'] != hour or first['priority']:
        failures.append('order: a default ticket is promoted %g s after its arrival (priority %s), expected %g s'
            % (first['promote_at'] - first['arrival'], first['priority'], hour))
    later = dict(ticket_data(options, options.command, 10.0), name='b')
    options.priority = True
    urgent = dict(ticket_data(options, options.command, 0.5 * hour), name='p')
    tickets = [first, later, urgent]
    def order(now):
        return [ticket['name'] for ticket in sorted(tickets, key=lambda ticket: ticket_order(ticket, now))]
    if order(hour - 1.0) != ['p', 'a', 'b']:
        failures.append('order: a priority ticket did not come first before the promotion: %s' % order(hour - 1.0))
    if order(hour) != ['a', 'p', 'b']:
        failures.append('order: the ticket waiting an hour was not promoted before a later priority one: %s' % order(hour))
    if order(hour + 10.0) != ['a', 'b', 'p']:
        failures.append('order: promoted tickets did not keep their arrival order: %s' % order(hour + 10.0))
    return failures


def selftest_usage(work):
    """Usage errors exit 2 with their reason, and a lock directory that cannot be made exits 75 with it."""
    failures = []
    script = os.path.abspath(__file__)
    blocker = os.path.join(work, 'NotADirectory')
    open(blocker, 'w').close()
    cases = [
        (['--kind', 'build', '--slots', '0', '--build-lock-directory', os.path.join(work, 'Usage')], 2, 'at least 1'),
        (['--slots', '2', '--build-lock-directory', os.path.join(work, 'Usage')], 2, 'need --kind build'),
        (['--kind', 'build', '--slots', '2'], 2, 'private semaphore only'),
        (['--normal-cpu-priority'], 2, 'needs --kind build'),
        (['--poll-seconds', '0'], 2, '--poll-seconds must be positive'),
        (['--lock-directory', os.path.join(blocker, 'Lock'), '--wait', '0.01'], c_ExitNotAcquired, 'cannot queue'),
    ]
    for arguments, expected, message in cases:
        result = subprocess.run([sys.executable, '-I', script, '--label', 'usage'] + arguments + ['--', sys.executable, '-c', 'pass'],
            stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
        errors = result.stderr.decode('utf-8', 'replace')
        if result.returncode != expected or message not in errors:
            failures.append('usage: %s exited %d, expected %d with %r: %r' % (arguments, result.returncode, expected, message, errors))
    return failures


# A command that writes its CPU priority (the priority class on Windows, elsewhere the nice level), that of a process it
# starts, and whether MSBuild may take over other builds' nodes, to the file it is given.
c_PriorityCommand = '''import os, subprocess, sys
def priority():
    if os.name != "nt":
        return os.nice(0)
    import ctypes
    kernel = ctypes.WinDLL("kernel32")
    kernel.GetCurrentProcess.restype = ctypes.c_void_p
    kernel.GetPriorityClass.argtypes = [ctypes.c_void_p]
    return kernel.GetPriorityClass(kernel.GetCurrentProcess())
if sys.argv[2] == "child":
    print(priority())
else:
    child = subprocess.run([sys.executable, "-I", "-c", sys.argv[3], "", "child"], capture_output=True, text=True, timeout=60)
    with open(sys.argv[1], "w") as file:
        reuse = "own nodes" if os.environ.get("MSBUILDDISABLENODEREUSE") == "1" else "shared nodes"
        file.write("%d %s %s" % (priority(), child.stdout.strip(), reuse))
'''


def selftest_cpu_priority(work):
    """A build's command and what it starts run below the normal CPU priority; the GPU lock's command, a build asked not
    to yield and one that takes every slot run at the normal one, on Windows also from a PerfLock started below it."""
    failures = []
    if os.name == 'nt':
        normal, below = subprocess.NORMAL_PRIORITY_CLASS, subprocess.BELOW_NORMAL_PRIORITY_CLASS
    else:
        normal = os.nice(0)
        below = min(normal + c_BuildNiceLevel, 19)
    cases = [('build', ['--kind', 'build'], below, 0), ('build-normal', ['--kind', 'build', '--normal-cpu-priority'], normal, 0),
        ('build-all', ['--kind', 'build', '--slots-all'], normal, 0), ('gpu', [], normal, 0)]
    if os.name == 'nt':
        # A PerfLock started below the normal priority (from a yielding build's shell) still times at the normal one.
        cases.append(('gpu-from-below', [], normal, subprocess.BELOW_NORMAL_PRIORITY_CLASS))
    # The nodes' setting is the caller's own where PerfLock leaves it alone.
    environment = {name: value for name, value in os.environ.items() if name != 'MSBUILDDISABLENODEREUSE'}
    for name, arguments, priority, start_flags in cases:
        # MSBuild is Windows' own: elsewhere nothing is said about its nodes.
        nodes = 'own nodes' if name == 'build' and os.name == 'nt' else 'shared nodes'
        expected = '%d %d %s' % (priority, priority, nodes)
        path = os.path.join(work, 'priority-%s.txt' % name)
        result = subprocess.run([sys.executable, '-I', os.path.abspath(__file__), '--label', name, '--wait', '1', '--limit', '2',
            '--lock-directory', os.path.join(work, 'PriorityGPU'), '--build-lock-directory', os.path.join(work, 'PriorityBuild')]
            + arguments + ['--', sys.executable, '-I', '-c', c_PriorityCommand, path, 'parent', c_PriorityCommand],
            stdin=subprocess.DEVNULL, capture_output=True, env=environment, creationflags=start_flags, timeout=180)
        try:
            with open(path, encoding='utf-8') as file:
                found = file.read()
        except OSError:
            found = 'nothing'
        if result.returncode != 0 or found != expected:
            failures.append('cpu priority: %s exited %d and ran as %r (command, child, MSBuild), expected %r: %r' % (name,
                result.returncode, found, expected, result.stderr.decode('utf-8', 'replace')))
    return failures


def selftest_interrupt(work):
    """An interrupt while waiting (Ctrl+C; Ctrl+Break on Windows, SIGTERM on POSIX) exits 130 and removes the ticket. It
    runs in this process: a thread raises the signal once the ticket is queued, as the console or a harness would."""
    failures = []
    signals = [('SIGINT', signal.SIGINT), ('SIGBREAK', signal.SIGBREAK) if os.name == 'nt' else ('SIGTERM', signal.SIGTERM)]
    for name, number in signals:
        directory = os.path.join(work, 'Interrupt' + name)
        os.makedirs(directory)
        options = make_parser().parse_args(['--label', 'interrupt', '--wait', '1', '--poll-seconds', '0.05',
            '--lock-directory', directory, '--build-lock-directory', os.path.join(directory, 'Build'), '--',
            sys.executable, '-c', 'pass'])
        check_options(options)
        holder = hold_gpu_lock(directory)
        def raise_when_queued():
            if wait_until(lambda: [ticket['label'] for ticket in list_tickets(directory, time.time()) or []] == ['interrupt'], timeout=30):
                signal.raise_signal(number)
        thread = threading.Thread(target=raise_when_queued)
        errors = io.StringIO()
        saved = sys.stderr
        sys.stderr = errors
        try:
            thread.start()
            code = run_locked(options, options.command)
        except KeyboardInterrupt:
            code = None
        finally:
            sys.stderr = saved
            thread.join()
            holder.close()
        if code != c_ExitInterrupted or 'interrupted' not in errors.getvalue():
            failures.append('interrupt: %s while waiting gave %s, expected %d: %r' % (name, code, c_ExitInterrupted, errors.getvalue()))
        left = [entry for entry in os.listdir(directory) if entry.startswith(c_TicketPrefix)]
        if left:
            failures.append('interrupt: %s left %s' % (name, left))
    return failures


def selftest_interrupt_while_queueing(work):
    """An interrupt that comes while the ticket is being made (its file exists, the caller does not hold it yet) exits
    130 and leaves no ticket. The signal is raised from inside the ticket's creation, where its lock is taken, which a
    signal from outside only hits by chance (CI's Linux runner did, through selftest_interrupt's thread)."""
    failures = []
    signals = [('SIGINT', signal.SIGINT), ('SIGBREAK', signal.SIGBREAK) if os.name == 'nt' else ('SIGTERM', signal.SIGTERM)]
    original_try_lock = globals()['try_lock']
    for name, number in signals:
        directory = os.path.join(work, 'InterruptQueueing' + name)
        os.makedirs(directory)
        options = make_parser().parse_args(['--label', 'interrupt', '--wait', '1', '--poll-seconds', '0.05',
            '--lock-directory', directory, '--build-lock-directory', os.path.join(directory, 'Build'), '--',
            sys.executable, '-c', 'pass'])
        check_options(options)
        holder = hold_gpu_lock(directory)
        raised = []
        def try_lock_and_raise(handle, offset=0):
            locked = original_try_lock(handle, offset)
            if locked and offset == c_TicketLockOffset and not raised:
                raised.append(True)
                signal.raise_signal(number)
            return locked
        globals()['try_lock'] = try_lock_and_raise
        errors = io.StringIO()
        saved = sys.stderr
        sys.stderr = errors
        try:
            code = run_locked(options, options.command)
        except KeyboardInterrupt:
            code = None
        finally:
            sys.stderr = saved
            globals()['try_lock'] = original_try_lock
            holder.close()
        if not raised:
            failures.append('interrupt while queueing: %s was never raised (the ticket takes no lock?)' % name)
        if code != c_ExitInterrupted or 'interrupted' not in errors.getvalue():
            failures.append('interrupt while queueing: %s gave %s, expected %d: %r' % (name, code, c_ExitInterrupted,
                errors.getvalue()))
        left = [entry for entry in os.listdir(directory) if entry.startswith(c_TicketPrefix)]
        if left:
            failures.append('interrupt while queueing: %s left %s' % (name, left))
    return failures


def selftest_queue(work):
    """The queue with real processes, under private locks and short polls."""
    failures = (selftest_order() + selftest_usage(work) + selftest_interrupt(work)
        + selftest_interrupt_while_queueing(work))

    # Three waiters are served in the order they arrived, while a holder without a ticket keeps the lock; --status lists
    # them in that order.
    test = QueueTest(work, 'Arrival')
    holder = hold_gpu_lock(test.gpu_directory)
    for name in ('first', 'second', 'third'):
        test.start(name)
        if not test.wait_queued(test.gpu_directory, name):
            failures.append('arrival: %s never queued: %r' % (name, test.errors(name)))
    if test.served():
        failures.append('arrival: %s ran while another process held the lock' % test.served())
    code, printed = test.status()
    places = [printed.find('\n    %d. %s (pid ' % (position, name)) for position, name in enumerate(('first', 'second', 'third'), 1)]
    if code != 0 or 'held by unknown holder\n  queue:\n' not in printed or -1 in places or places != sorted(places):
        failures.append('status: the GPU queue was printed as %r (exit code %d)' % (printed, code))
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

    # A normal waiter whose --wait is longer than its promotion time (an hour, here 6 seconds) goes before a later
    # priority one once promoted. Before the promotion the priority one is first; that is checked only while the patient
    # ticket's promotion is still ahead (a slow start of the second waiter on a loaded machine can take longer).
    test = QueueTest(work, 'Promotion')
    holder = hold_gpu_lock(test.gpu_directory)
    test.start('patient', '--promote-minutes', '0.1')
    test.wait_queued(test.gpu_directory, 'patient')
    test.start('priority', '--priority')
    test.wait_queued(test.gpu_directory, 'priority')
    now = time.time()
    tickets = list_tickets(test.gpu_directory, now) or []
    patient = next((ticket for ticket in tickets if ticket['label'] == 'patient'), None)
    if patient is None:
        failures.append('promotion: the patient ticket is not queued: %s' % [ticket['label'] for ticket in tickets])
    elif now < patient['promote_at'] and [ticket['label'] for ticket in tickets][:1] != ['priority']:
        failures.append('promotion: the priority ticket was not first before the promotion: %s' % [ticket['label'] for ticket in tickets])
    if not wait_until(lambda: test.queued(test.gpu_directory)[:1] == ['patient'], timeout=30):
        failures.append('promotion: the patient ticket never came first: %s' % test.queued(test.gpu_directory))
    release_after_polls(holder)
    check_served(test, failures, 'promotion', ['patient', 'priority'])

    # The ticket of a waiter that was killed (it removed nothing) is skipped and removed, and so is an old ticket that
    # never got content (its owner died between creating and writing it); a new one without content is being written.
    test = QueueTest(work, 'Dead')
    holder = hold_gpu_lock(test.gpu_directory)
    dead = test.start('dead')
    test.wait_queued(test.gpu_directory, 'dead')
    dead.kill()
    dead.wait()
    test.waiters.pop('dead')[1].close()
    if not any(name.startswith(c_TicketPrefix) for name in os.listdir(test.gpu_directory)):
        failures.append('dead: the killed waiter left no ticket, so the case tests nothing')
    unwritten = os.path.join(test.gpu_directory, c_TicketPrefix + '0-unwritten' + c_TicketSuffix)
    writing = os.path.join(test.gpu_directory, c_TicketPrefix + '1-writing' + c_TicketSuffix)
    open(unwritten, 'w').close()
    open(writing, 'w').close()
    old = time.time() - c_UnwrittenTicketSeconds - 1.0
    os.utime(unwritten, (old, old))
    list_tickets(test.gpu_directory, time.time())
    if os.path.exists(unwritten) or not os.path.exists(writing):
        failures.append('dead: an old ticket without content stayed (%s) or a new one was removed (%s)'
            % (os.path.exists(unwritten), not os.path.exists(writing)))
    remove_quietly(writing)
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

    # A fifth build waits until one of four ends, a later priority build goes before it, and --status lists the slots'
    # holders and the queue.
    test = QueueTest(work, 'Builds')
    for index in range(1, 5):
        test.start('build%d' % index, '--kind', 'build', release=True)
        if not wait_until(lambda: len(test.served()) == index):
            failures.append('builds: build%d did not start beside %s: %r' % (index, test.served(), test.errors('build%d' % index)))
    test.start('build5', '--kind', 'build', release=True)
    test.wait_queued(test.build_directory, 'build5')
    test.start('build6', '--kind', 'build', '--priority', release=True)
    test.wait_queued(test.build_directory, 'build6')
    time.sleep(0.5)  # Ten polls of the waiting builds: they must still wait
    if 'build5' in test.served() or 'build6' in test.served():
        failures.append('builds: a fifth build ran beside four')
    code, printed = test.status()
    slots = re.findall(r'  slot (\d): (build\d) \(', printed)
    if code != 0 or 'GPU lock' not in printed or '4 of 4 held' not in printed or len(slots) != 4 or \
            not re.search(r'\n    1\. build6 \(pid \d+, priority, ', printed) or not re.search(r'\n    2\. build5 \(pid \d+, normal, ', printed):
        failures.append('status: exit code %d, printed %r' % (code, printed))
    test.release('build2')
    if not wait_until(lambda: 'build6' in test.served()):
        failures.append('builds: the priority build did not start when one of four ended')
    time.sleep(0.3)
    test.release('build3')
    if not wait_until(lambda: 'build5' in test.served()):
        failures.append('builds: the fifth build did not start when another of four ended')
    check_served(test, failures, 'builds', ['build1', 'build2', 'build3', 'build4', 'build6', 'build5'])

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

    # A --slots-all waiter that is no longer first gives back the slots it took, so that the one before it (here a
    # later priority one) gets every slot and both are served, the first long before the second's wait runs out.
    test = QueueTest(work, 'SlotsAllYield')
    test.start('build', '--kind', 'build', '--slots', '2', release=True)
    wait_until(lambda: test.served() == ['build'])
    test.start('first', '--kind', 'build', '--slots', '2', '--slots-all')
    if not wait_until(lambda: is_file_locked(slot_lock_path(test.build_directory, 1)), timeout=30):
        failures.append('slots-all yield: the first --slots-all waiter never took the free slot')
    code, printed = test.status('--slots', '2')
    if 'first (pid' not in printed or 'while it waits for every slot' not in printed:
        failures.append('slots-all yield: --status did not name the waiter keeping a slot: %r' % printed)
    test.start('urgent', '--kind', 'build', '--slots', '2', '--slots-all', '--priority')
    test.wait_queued(test.build_directory, 'urgent')
    started = time.monotonic()
    test.release('build')
    if not wait_until(lambda: test.served()[:2] == ['build', 'urgent'], timeout=30):
        failures.append('slots-all yield: the priority waiter was not served after %.1f s: %s'
            % (time.monotonic() - started, test.served()))
    check_served(test, failures, 'slots-all yield', ['build', 'urgent', 'first'])

    # Killing the holder alone (not its command) never frees its slot while the command runs: Windows ends the command
    # with its holder (the job), POSIX keeps the slot held by the command (it holds the lock's descriptor).
    test = QueueTest(work, 'Orphan')
    holder = test.start('first', '--kind', 'build', '--slots', '1', release=True)
    if not wait_until(lambda: test.command_pid('first') is not None):
        failures.append('orphan: the first build never ran: %r' % test.errors('first'))
    else:
        pid = test.command_pid('first')
        holder.kill()
        holder.wait()
        test.waiters.pop('first')[1].close()
        test.start('second', '--kind', 'build', '--slots', '1')
        wait_until(lambda: 'second' in test.served() or not process_alive(pid), timeout=10)
        time.sleep(0.5)
        if 'second' in test.served() and process_alive(pid):
            failures.append('orphan: a second build ran beside the command of a killed holder')
        test.release('first')
        if not wait_until(lambda: 'second' in test.served()):
            failures.append('orphan: the second build never ran: %r' % test.errors('second'))
        if not wait_until(lambda: not process_alive(pid), timeout=30):
            failures.append('orphan: the command of the killed holder still runs')
        check_served(test, failures, 'orphan', ['first', 'second'])

    # What a GPU command leaves running is ended with it. Its output goes to a file: what is left would keep a pipe open.
    leftover = os.path.join(work, 'leftover.pid')
    with open(os.path.join(work, 'leftover.err'), 'wb') as error:
        code = subprocess.call([sys.executable, '-I', os.path.abspath(__file__), '--label', 'leftover', '--wait', '1',
            '--limit', '2', '--lock-directory', os.path.join(work, 'Leftover'), '--', sys.executable, '-I', '-c',
            c_LeavingCommand, leftover], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=error, timeout=120)
    try:
        with open(leftover, encoding='utf-8') as file:
            pid = int(file.read())
    except (OSError, ValueError):
        pid = None
    if code != 0 or pid is None:
        with open(os.path.join(work, 'leftover.err'), 'rb') as file:
            failures.append('leftover: exit code %d, pid %s: %r' % (code, pid, file.read().decode('utf-8', 'replace')))
    elif not wait_until(lambda: not process_alive(pid), timeout=10):
        failures.append('leftover: what the command left running (pid %d) still runs' % pid)
    return failures


def selftest():
    work = tempfile.mkdtemp(prefix='PerfLockSelftest')
    try:
        failures, programs = selftest_streams(work)
        failures += selftest_cpu_priority(work)
        failures += selftest_queue(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    for failure in failures:
        print('selftest: ' + failure, file=sys.stderr)
    print('selftest: %s' % ('failed' if failures else 'passed (%s; CPU priorities; the queue)' % ', '.join(programs)))
    return 1 if failures else 0


def main():
    parser = make_parser()
    options = parser.parse_args()
    if options.selftest:
        return selftest()
    problem = check_options(options)
    if problem:
        parser.print_usage(sys.stderr)
        print('PerfLock.py: %s' % problem, file=sys.stderr)
        return 2
    if options.status:
        print_status(options)
        return 0
    return run_locked(options, options.command)


if __name__ == '__main__':
    sys.exit(main())
