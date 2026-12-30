# SPDX-License-Identifier: MIT
"""What the system knows of a running process: processor time and resident memory."""

import ctypes
import os
import subprocess
import sys
from pathlib import Path

DARWIN = sys.platform == "darwin"
PROC_PIDTASKINFO = 4


class TaskInfo(ctypes.Structure):
    """`struct proc_taskinfo` of <sys/proc_info.h>; its times are in units of the timebase."""

    _fields_ = [
        ("virtual_size", ctypes.c_uint64),
        ("resident_size", ctypes.c_uint64),
        ("total_user", ctypes.c_uint64),
        ("total_system", ctypes.c_uint64),
        ("threads_user", ctypes.c_uint64),
        ("threads_system", ctypes.c_uint64),
        ("counts", ctypes.c_int32 * 12),
    ]


class Timebase(ctypes.Structure):
    _fields_ = [("numer", ctypes.c_uint32), ("denom", ctypes.c_uint32)]


def task_info(pid: int) -> TaskInfo:
    info = TaskInfo()
    size = ctypes.sizeof(info)
    system = ctypes.CDLL(None, use_errno=True)
    if (
        system.proc_pidinfo(pid, PROC_PIDTASKINFO, ctypes.c_uint64(0), ctypes.byref(info), size)
        != size
    ):
        raise ProcessLookupError(ctypes.get_errno(), f"no task information on process {pid}")
    return info


def cpu_seconds(pid: int) -> float:
    """The processor time of a process, all threads, user and system."""
    if DARWIN:
        base = Timebase()
        ctypes.CDLL(None).mach_timebase_info(ctypes.byref(base))
        info = task_info(pid)
        return (info.total_user + info.total_system) * base.numer / base.denom / 1e9
    fields = Path(f"/proc/{pid}/stat").read_text().rpartition(")")[2].split()
    return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")


def resident_bytes(pid: int) -> int:
    if DARWIN:
        return task_info(pid).resident_size
    return _status(pid, "VmRSS")


def peak_resident_bytes(pid: int) -> int:
    """The most the kernel saw; macOS keeps no such figure for a running process, so there it is
    what the process has now."""
    return resident_bytes(pid) if DARWIN else _status(pid, "VmHWM")


def _status(pid: int, name: str) -> int:
    for line in Path(f"/proc/{pid}/status").read_text().splitlines():
        if line.startswith(name + ":"):
            return int(line.split()[1]) * 1024
    raise ValueError(f"no {name} for process {pid}")


def named_cpu_seconds(name: str) -> float:
    """The processor time of every process with this command name together."""
    listed = subprocess.run(
        ["ps", "-A", "-o", "pid=,ucomm="], capture_output=True, text=True, check=True
    ).stdout
    total = 0.0
    for line in listed.splitlines():
        pid, _, command = line.strip().partition(" ")
        if command.strip() == name:
            try:
                total += cpu_seconds(int(pid))
            except (OSError, ProcessLookupError):
                pass  # Gone since, or not ours to see.
    return total
