"""Memory the machine can still give to new processes, for sizing worker pools. Takes the place of TotK Recomp's
tools/hostmem.py, which knows Windows only."""


def available_ram():
    """Bytes of physical memory new processes can take, or None when the system does not say (/proc/meminfo)."""
    try:
        with open('/proc/meminfo') as f:
            return next(int(line.split()[1]) * 1024 for line in f if line.startswith('MemAvailable:'))
    except (OSError, StopIteration, ValueError):
        return None
