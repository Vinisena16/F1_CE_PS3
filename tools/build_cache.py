"""Results kept between two builds of a season pack: encoded textures and imported models, in <pack>/.build_cache.

A result is stored under the checksum of everything it is made from (the files' bytes, the options and the tools
themselves), so an entry never goes out of date: another input is another name. The folder can be deleted at any time
(the next build makes the results again); a full build removes the entries it did not use.
"""
import hashlib
import os
import zlib
from pathlib import Path

FOLDER = '.build_cache'
_TOOLS = ('gtf.py', 'sg.py', 'season_pack.py')      # a change in what makes the results makes them again


def digest(*parts):
    """Checksum of values (bytes, or anything with a repr) one after the other."""
    h = hashlib.sha1()
    for p in parts:
        b = p if isinstance(p, (bytes, bytearray)) else repr(p).encode()
        h.update(b'%d:' % len(b))
        h.update(b)
    return h.hexdigest()


def tools_digest():
    return digest(*(Path(__file__).with_name(f).read_bytes() for f in _TOOLS))


class Cache:
    """folder None: kept in memory only (this process)."""

    def __init__(self, folder=None, version=''):
        self.folder, self.version, self.memory = Path(folder) if folder else None, version, {}

    def key(self, *parts):
        return digest(self.version, *parts)

    def path(self, key):
        return self.folder / f'{key}.z'

    def has(self, key):
        """Whether there is an entry; marks it as used by this build (prune)."""
        if self.folder is None:
            return key in self.memory
        try:
            os.utime(self.path(key))
            return True
        except OSError:
            return False

    def get(self, key):
        if self.folder is None:
            return self.memory.get(key)
        try:
            data = zlib.decompress(self.path(key).read_bytes())
            os.utime(self.path(key))
            return data
        except (OSError, zlib.error):       # none, or cut short: made again
            return None

    def put(self, key, data):
        if self.folder is None:
            self.memory[key] = data
            return
        try:
            self.folder.mkdir(exist_ok=True)
            tmp = self.path(key).with_suffix(f'.{os.getpid()}')
            tmp.write_bytes(zlib.compress(data, 1))
            tmp.replace(self.path(key))
        except OSError:         # disk full, or another process has the file open: only the next build is slower
            pass

    def prune(self, since):
        """Deletes the entries last used before `since` (time.time())."""
        for f in self.folder.glob('*') if self.folder else ():
            try:
                if f.stat().st_mtime < since - 5:
                    f.unlink()
            except OSError:
                pass
