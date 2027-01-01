// PC stand-in for FreeBSD's mount list, for tools/test_updater.sh: nothing is ever mounted.
#pragma once
struct statfs { char f_mntfromname[64], f_mntonname[64], f_fstypename[16]; long f_bavail, f_bsize; };
#define MNT_NOWAIT 0
inline int getfsstat(struct statfs *, long, int) { return 0; }
inline int statfs(const char *, struct statfs *) { return -1; }
inline int unmount(const char *, int) { return -1; }
