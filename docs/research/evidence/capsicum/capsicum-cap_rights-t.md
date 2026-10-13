# FreeBSD Capsicum `cap_rights_t` — capability "object type × rights" reference

Primary-source research note. Every claim below is followed by a **verbatim quote** and the
**exact URL** it came from. Nothing here is inferred from secondary write-ups; where a claim
could not be confirmed in a primary source it is marked **NOT FOUND**.

Sources fetched (all retrieved 2026-10-11):

| # | Source | URL |
|---|---|---|
| S1 | `rights(4)`, FreeBSD 15.1-RELEASE, May 22, 2025 | <https://man.freebsd.org/cgi/man.cgi?query=rights&sektion=4> |
| S2 | `cap_enter(2)`, FreeBSD 15.1-RELEASE, March 9, 2023 | <https://man.freebsd.org/cgi/man.cgi?query=cap_enter&sektion=2> |
| S3 | `cap_rights_init(3)`, FreeBSD 15.1-RELEASE, November 25, 2023 | <https://man.freebsd.org/cgi/man.cgi?query=cap_rights_init&sektion=3> |
| S4 | `capsicum(4)`, FreeBSD 15.1-RELEASE, January 23, 2026 | <https://man.freebsd.org/cgi/man.cgi?query=capsicum&sektion=4> |
| S5 | `cap_rights_limit(2)`, FreeBSD 15.1-RELEASE, April 27, 2024 | <https://man.freebsd.org/cgi/man.cgi?query=cap_rights_limit&sektion=2> |
| S6 | `cap_fcntls_limit(2)`, FreeBSD 15.1-RELEASE, March 9, 2023 | <https://man.freebsd.org/cgi/man.cgi?query=cap_fcntls_limit&sektion=2> |
| S7 | `cap_ioctls_limit(2)`, FreeBSD 15.1-RELEASE, March 9, 2023 | <https://man.freebsd.org/cgi/man.cgi?query=cap_ioctls_limit&sektion=2> |
| S8 | `intro(2)` (errno list, `ECAPMODE`), FreeBSD 15.1-RELEASE, April 19, 2024 | <https://man.freebsd.org/cgi/man.cgi?query=intro&sektion=2> |
| S9 | `sys/sys/capsicum.h`, branch `releng/15.1` | <https://cgit.freebsd.org/src/plain/sys/sys/capsicum.h?h=releng/15.1> |
| S10 | `sys/sys/capsicum.h`, branch `main` (FreeBSD 16.0-CURRENT) | <https://cgit.freebsd.org/src/plain/sys/sys/capsicum.h> |
| S11 | `sys/sys/caprights.h`, branch `main` (`cap_rights_t` typedef) | <https://cgit.freebsd.org/src/plain/sys/sys/caprights.h> |
| S12 | Watson, Anderson, Laurie, Kennaway, "Capsicum: practical capabilities for UNIX", USENIX Security 2010 | <https://www.usenix.org/legacy/events/sec10/tech/full_papers/Watson.pdf> |
| S13 | `sys/kern/subr_syscall.c`, `releng/15.1` (`SYF_CAPENABLED` check) | <https://cgit.freebsd.org/src/plain/sys/kern/subr_syscall.c?h=releng/15.1> |
| S14 | `sys/kern/vfs_lookup.c`, `releng/15.1` (`ECAPMODE` return) | <https://cgit.freebsd.org/src/plain/sys/kern/vfs_lookup.c?h=releng/15.1> |
| S15 | `sys/sys/sysent.h`, `releng/15.1` (`SYF_CAPENABLED` definition) | <https://cgit.freebsd.org/src/plain/sys/sys/sysent.h?h=releng/15.1> |
| S16 | `sys/kern/sys_capability.c`, `releng/15.1` (`cap_enter`/`cap_getmode`) | <https://cgit.freebsd.org/src/plain/sys/kern/sys_capability.c?h=releng/15.1> |
| S17 | `sys/kern/syscalls.master`, `releng/15.1` (`CAPENABLED` tags) | <https://cgit.freebsd.org/src/plain/sys/kern/syscalls.master?h=releng/15.1> |

Notes on the two paper URLs the task named:

- `https://www.usenix.org/legacy/events/sec10/tech/full_papers/Watson.pdf` — **works** (HTTP 200,
  333,982 bytes, 21 pages). This is the full proceedings paper and is the copy used for all paper
  quotes below.
- `https://www.cl.cam.ac.uk/research/security/ctsrd/pdfs/2010-usenixsec-capsicum.pdf` — **HTTP 404
  Not Found**. The same file also 404s at `https://www.cl.cam.ac.uk/research/security/ctsrd/...`.
  If a mirror is needed, the USENIX "`;login:`" version is at
  <https://www.usenix.org/system/files/login/issues/login_dec_2010.pdf> (the December 2010 `;login:`
  issue; the article is abridged relative to the 21-page proceedings paper).

---

## 1. Complete list of `CAP_*` rights from `rights(4)`, grouped by what they apply to

`rights(4)` presents the rights as a single flat alphabetical list with one sentence of prose
each. It does **not** itself print object-type headings; the groupings below are **mine**, derived
from each right's own quoted description on `rights(4)` (S1). The only object-type partitioning
present in the primary sources is the comment structure of `sys/sys/capsicum.h` (S9/S10), which
divides the rights into `/* General file I/O. */`, `/* Lookups - used to constrain *at() calls. */`,
`/* VFS methods. */`, `/* Socket operations. */`, `/* Mandatory Access Control. */`,
`/* Methods on semaphores. */`, `/* Strange and powerful rights that should not be given lightly. */`,
`/* Process management via process descriptors. */`, `/* Extended attributes. */`,
`/* Access Control Lists. */` — and that grouping is also a *code-organisation* grouping, not a
per-type runtime namespace (see §6).

The framing quote from `rights(4)` (S1):

> The complete list of capability rights is provided below. The _cap\_rights\_t_ type is used to store list of capability rights. The [_cap\_rights\_init_(3)] family of functions should be used to manage the structure.

and the critical structural caveat (S1):

> Note that rights are not simple bitmasks (and cannot be bitwise-ORed together). See [_cap\_rights\_init_(3)] for details.

### 1a. File-descriptor / file-content rights ("General file I/O")

| Right | `rights(4)` description (verbatim) |
|---|---|
| `CAP_READ` | "Permit aio_read(2) (CAP_SEEK is also required), openat(2) with the O_RDONLY flag, read(2), readv(2), recv(2), recvfrom(2), recvmsg(2), pread(2) (CAP_SEEK is also required), preadv(2) (CAP_SEEK is also required), getdents(2), getdirentries(2), and related system calls." |
| `CAP_WRITE` | "Allow aio_write(2), openat(2) with O_WRONLY and O_APPEND flags set, send(2), sendmsg(2), sendto(2), write(2), writev(2), pwrite(2), pwritev(2) and related system calls. For sendto(2) with a non-NULL connection address, CAP_CONNECT is also required. For openat(2) with the O_WRONLY flag, but without the O_APPEND or O_TRUNC flag, CAP_SEEK is also required. For aio_write(2), pwrite(2) and pwritev(2) CAP_SEEK is also required." |
| `CAP_SEEK` | "Permit operations that seek on the file descriptor, such as lseek(2), but also required for I/O system calls that can read or write at any position in the file, such as pread(2) and pwrite(2)." |
| `CAP_PREAD` | "An alias to CAP_READ and CAP_SEEK." |
| `CAP_PWRITE` | "An alias to CAP_SEEK and CAP_WRITE." |
| `CAP_MMAP` | "Permit mmap(2) with the PROT_NONE protection." |
| `CAP_MMAP_R` | "Permit mmap(2) with the PROT_READ protection. This right includes the CAP_READ and CAP_SEEK rights." |
| `CAP_MMAP_W` | "Permit mmap(2) with the PROT_WRITE protection. This right includes the CAP_WRITE and CAP_SEEK rights." |
| `CAP_MMAP_X` | "Permit mmap(2) with the PROT_EXEC protection. This right includes the CAP_SEEK right." |
| `CAP_MMAP_RX` | "An alias to CAP_MMAP_R and CAP_MMAP_X." |
| `CAP_MMAP_WX` | "An alias to CAP_MMAP_W and CAP_MMAP_X." |
| `CAP_MMAP_RW` | "An alias to CAP_MMAP_R and CAP_MMAP_W." |
| `CAP_MMAP_RWX` | "An alias to CAP_MMAP_R, CAP_MMAP_W and CAP_MMAP_X." |
| `CAP_CREATE` | "Permit openat(2) with the O_CREAT flag." |
| `CAP_FEXECVE` | "Permit fexecve(2) and openat(2) with the O_EXEC flag; CAP_READ is also required." |
| `CAP_FSYNC` | "Permit aio_fsync(2), fdatasync(2), fsync(2) and openat(2) with O_DSYNC, O_FSYNC, or O_SYNC flag." |
| `CAP_FTRUNCATE` | "Permit ftruncate(2) and openat(2) with the O_TRUNC flag." |

### 1b. Directory / path-resolution rights ("Lookups - used to constrain `*at()` calls" and "VFS methods")

| Right | `rights(4)` description (verbatim) |
|---|---|
| `CAP_LOOKUP` | "Permit the file descriptor to be used as a starting directory for calls such as linkat(2), openat(2), and unlinkat(2)." |
| `CAP_UNLINKAT` | "Permit unlinkat(2) and renameat(2). This right is only required for renameat(2) on the destination directory descriptor if the destination object already exists and will be removed by the rename. This right includes the CAP_LOOKUP right." |
| `CAP_RENAMEAT_SOURCE` | "Permit renameat(2) on the source directory descriptor. This right includes the CAP_LOOKUP right." |
| `CAP_RENAMEAT_TARGET` | "Permit renameat(2) on the target directory descriptor. This right includes the CAP_LOOKUP right." |
| `CAP_LINKAT_SOURCE` | "Permit linkat(2) on the source directory descriptor. This right includes the CAP_LOOKUP right." |
| `CAP_LINKAT_TARGET` | "Permit linkat(2) on the target directory descriptor. This right includes the CAP_LOOKUP right." |
| `CAP_MKDIRAT` | "Permit mkdirat(2). This right includes the CAP_LOOKUP right." |
| `CAP_MKFIFOAT` | "Permit mkfifoat(2). This right includes the CAP_LOOKUP right." |
| `CAP_MKNODAT` | "Permit mknodat(2). This right includes the CAP_LOOKUP right." |
| `CAP_SYMLINKAT` | "Permit symlinkat(2). This right includes the CAP_LOOKUP right." |
| `CAP_BINDAT` | "Permit bindat(2). This right has to be present on the directory descriptor. This right includes the CAP_LOOKUP right." |
| `CAP_CONNECTAT` | "Permit connectat(2). This right has to be present on the directory descriptor. This right includes the CAP_LOOKUP right." |
| `CAP_FCHDIR` | "Permit fchdir(2)." |
| `CAP_FCHFLAGS` | "Permit fchflags(2) and chflagsat(2) if the CAP_LOOKUP right is also present." |
| `CAP_CHFLAGSAT` | "An alias to CAP_FCHFLAGS and CAP_LOOKUP." |
| `CAP_FCHMOD` | "Permit fchmod(2) and fchmodat(2) if the CAP_LOOKUP right is also present." |
| `CAP_FCHMODAT` | "An alias to CAP_FCHMOD and CAP_LOOKUP." |
| `CAP_FCHOWN` | "Permit fchown(2) and fchownat(2) if the CAP_LOOKUP right is also present." |
| `CAP_FCHOWNAT` | "An alias to CAP_FCHOWN and CAP_LOOKUP." |
| `CAP_FSTAT` | "Permit fstat(2) and fstatat(2) if the CAP_LOOKUP right is also present." |
| `CAP_FSTATAT` | "An alias to CAP_FSTAT and CAP_LOOKUP." |
| `CAP_FSTATFS` | "Permit fstatfs(2)." |
| `CAP_FUTIMES` | "Permit futimens(2) and futimes(2), and permit futimesat(2) and utimensat(2) if the CAP_LOOKUP right is also present." |
| `CAP_FUTIMESAT` | "An alias to CAP_FUTIMES and CAP_LOOKUP." |
| `CAP_FPATHCONF` | "Permit fpathconf(2)." |
| `CAP_FCHROOT` | "Permit fchroot(2)." |
| `CAP_FSCK` | "Permit UFS background-fsck operations on the descriptor." |

### 1c. Socket-specific rights ("Socket operations", plus `CAP_BIND`/`CAP_CONNECT`)

| Right | `rights(4)` description (verbatim) |
|---|---|
| `CAP_ACCEPT` | "Permit accept(2) and accept4(2)." |
| `CAP_BIND` | "When not in capabilities mode, permit bind(2) and bindat(2) with special value AT_FDCWD in the _fd_ parameter. Note that sockets can also become bound implicitly as a result of connect(2) or send(2), and that socket options set with setsockopt(2) may also affect binding behavior." |
| `CAP_CONNECT` | "When not in capabilities mode, permit connect(2) and connectat(2) with special value AT_FDCWD in the _fd_ parameter. This right is also required for sendto(2) with a non-NULL destination address." |
| `CAP_GETPEERNAME` | "Permit getpeername(2)." |
| `CAP_GETSOCKNAME` | "Permit getsockname(2)." |
| `CAP_GETSOCKOPT` | "Permit getsockopt(2)." |
| `CAP_LISTEN` | "Permit listen(2); not much use (generally) without CAP_BIND." |
| `CAP_PEELOFF` | "Permit sctp_peeloff(2)." |
| `CAP_RECV` | "An alias to CAP_READ." |
| `CAP_SEND` | "An alias to CAP_WRITE." |
| `CAP_SETSOCKOPT` | "Permit setsockopt(2); this controls various aspects of socket behavior and may affect binding, connecting, and other behaviors with global scope." |
| `CAP_SHUTDOWN` | "Permit explicit shutdown(2); closing the socket will also generally shut down any connections on it." |

Note one **man-page/header discrepancy**: `rights(4)` describes `CAP_UNLINKAT` as "Permit unlinkat(2)
and renameat(2) … This right includes the CAP_LOOKUP right", but the `releng/15.1` header defines it
as `#define CAP_UNLINKAT (CAP_LOOKUP | 0x0000000010000000ULL)`, i.e. it includes `CAP_LOOKUP`
programmatically. The same pattern (prose says "if the CAP_LOOKUP right is also present" while the
header ORs `CAP_LOOKUP` in) applies to `CAP_FCHFLAGS`, `CAP_FCHMOD`, `CAP_FCHOWN`, `CAP_FSTAT`,
`CAP_FUTIMES` — compare the two columns in §4.

### 1d. Event monitoring, kqueue, and `fcntl`/`ioctl`

| Right | `rights(4)` description (verbatim) |
|---|---|
| `CAP_EVENT` | "Permit select(2), poll(2), and kevent(2) to be used in monitoring the file descriptor for events." |
| `CAP_KQUEUE` | "An alias to CAP_KQUEUE_CHANGE and CAP_KQUEUE_EVENT." |
| `CAP_KQUEUE_CHANGE` | "Permit kevent(2) on a kqueue(2) descriptor that modifies list of monitored events (the _changelist_ argument is non-NULL)." |
| `CAP_KQUEUE_EVENT` | "Permit kevent(2) on a kqueue(2) descriptor that monitors events (the _eventlist_ argument is non-NULL). CAP_EVENT is also required on file descriptors that will be monitored using kevent(2)." |
| `CAP_FCNTL` | "Permit fcntl(2). Note that only the F_GETFL, F_SETFL, F_GETOWN and F_SETOWN commands require this capability right. Also note that the list of permitted commands can be further limited with the cap_fcntls_limit(2) system call." |
| `CAP_FLOCK` | "Permit flock(2), fcntl(2) (with F_GETLK, F_SETLK, F_SETLKW or F_SETLK_REMOTE flag) and openat(2) (with O_EXLOCK or O_SHLOCK flag)." |
| `CAP_IOCTL` | "Permit ioctl(2). Be aware that this system call has enormous scope, including potentially global scope for some objects. The list of permitted ioctl commands can be further limited with the cap_ioctls_limit(2) system call." |
| `CAP_TTYHOOK` | "Allow configuration of TTY hooks, such as snp(4), on the file descriptor." |
| `CAP_INOTIFY_ADD` | "Permit inotify_add_watch(2) and inotify_add_watch_at(2)." |
| `CAP_INOTIFY_RM` | "Permit inotify_rm_watch(2)." |

### 1e. Process descriptors (PDF — process descriptor objects, not files)

| Right | `rights(4)` description (verbatim) |
|---|---|
| `CAP_PDGETPID` | "Permit pdgetpid(2)." |
| `CAP_PDKILL` | "Permit pdkill(2)." |
| `CAP_PDWAIT` | "Permit pdwait(2)." |

### 1f. Extended attributes and ACLs

| Right | `rights(4)` description (verbatim) |
|---|---|
| `CAP_EXTATTR_DELETE` | "Permit extattr_delete_fd(2)." |
| `CAP_EXTATTR_GET` | "Permit extattr_get_fd(2)." |
| `CAP_EXTATTR_LIST` | "Permit extattr_list_fd(2)." |
| `CAP_EXTATTR_SET` | "Permit extattr_set_fd(2)." |
| `CAP_ACL_CHECK` | "Permit acl_valid_fd_np(3)." |
| `CAP_ACL_DELETE` | "Permit acl_delete_fd_np(3)." |
| `CAP_ACL_GET` | "Permit acl_get_fd(3) and acl_get_fd_np(3)." |
| `CAP_ACL_SET` | "Permit acl_set_fd(3) and acl_set_fd_np(3)." |

### 1g. MAC (Mandatory Access Control) and POSIX semaphores

| Right | `rights(4)` description (verbatim) |
|---|---|
| `CAP_MAC_GET` | "Permit mac_get_fd(3)." |
| `CAP_MAC_SET` | "Permit mac_set_fd(3)." |
| `CAP_SEM_GETVALUE` | "Permit sem_getvalue(3)." |
| `CAP_SEM_POST` | "Permit sem_post(3)." |
| `CAP_SEM_WAIT` | "Permit sem_wait(3) and sem_trywait(3)." |

That is the **complete** set of `CAP_*` names printed by `rights(4)` (S1) — **82 names**, verified
by extracting every `CAP_[A-Z0-9_]+` token from the full page text. (For comparison,
`sys/sys/capsicum.h` on `releng/15.1` defines 102 `CAP_*` macros, because it also contains the
unused/reserved-filler names such as `CAP_UNUSED0_57`… and the header-only extras in §1h.)

### 1h. Names present in the header but NOT in `rights(4)` (state these separately)

Two identifiers exist in `sys/sys/capsicum.h` but have **no** `rights(4)` entry. They are therefore
**NOT FOUND in `rights(4)`**:

- `CAP_PDDUPFD` — S10 (`main`): `/* Allows pddupfd(2). */` / `#define CAP_PDDUPFD CAPRIGHT(1, 0x0000000000800000ULL)`. In `releng/15.1` (S9) this bit is `CAP_UNUSED1_23`-range filler; it is a newer addition.
- `CAP_PTRACE` — S10 (`main`): `/* Allows ptrace(PT_PROCDESC) */` / `#define CAP_PTRACE CAPRIGHT(1, 0x0000000001000000ULL)`.
- `CAP_POLL_EVENT` — S9/S10: `/* Backward compatibility. */ #define CAP_POLL_EVENT CAP_EVENT`.

---

## 2. Is `CAP_SEEK` a separate right from `CAP_READ`/`CAP_WRITE`?

**Yes — confirmed by both `rights(4)` and the header; and yes, `CAP_SEEK` must be granted
separately from `CAP_READ`/`CAP_WRITE`.** The `rights(4)` text that establishes the separation
(S1):

> CAP\_SEEK Permit operations that seek on the file descriptor, such as [_lseek_(2)], but also required for I/O system calls that can read or write at any position in the file, such as [_pread_(2)] and [_pwrite_(2)].

> CAP\_READ Permit [_aio\_read_(2)] (CAP\_SEEK is also required), [_openat_(2)] with the O\_RDONLY flag, [_read_(2)], [_readv_(2)], [_recv_(2)], [_recvfrom_(2)], [_recvmsg_(2)], [_pread_(2)] (CAP\_SEEK is also required), [_preadv_(2)] (CAP\_SEEK is also required), [_getdents_(2)], [_getdirentries_(2)], and related system calls.

> CAP\_WRITE Allow [_aio\_write_(2)], [_openat_(2)] with O\_WRONLY and O\_APPEND flags set, [_send_(2)], [_sendmsg_(2)], [_sendto_(2)], [_write_(2)], [_writev_(2)], [_pwrite_(2)], [_pwritev_(2)] and related system calls. For [_sendto_(2)] with a non-NULL connection address, CAP\_CONNECT is also required. For [_openat_(2)] with the O\_WRONLY flag, but without the O\_APPEND or O\_TRUNC flag, CAP\_SEEK is also required. For [_aio\_write_(2)], [_pwrite_(2)] and [_pwritev_(2)] CAP\_SEEK is also required.

The aliases make the composition explicit (S1):

> CAP\_PREAD An alias to CAP\_READ and CAP\_SEEK.

> CAP\_PWRITE An alias to CAP\_SEEK and CAP\_WRITE.

`cap_rights_init(3)` likewise treats `CAP_SEEK` as an independently settable/clearable right, and
shows a program deliberately removing it (S3):

> The functions documented here allow to manage the cap\_rights\_t structure.

> `cap_rights_set(&rights, CAP_READ, CAP_WRITE, CAP_FSTAT, CAP_SEEK);`

```c
     if (allow_write_and_seek)
	     cap_rights_set(&rights, CAP_WRITE, CAP_SEEK);

     if (dont_allow_seek)
	     cap_rights_clear(&rights, CAP_SEEK);
```

### "read/write implicitly allow seeking to the current position" — how the current sources state it

Not stated in those words in the man page. The two nearest primary-source statements are:

1. **`rights(4)`, on `CAP_MMAP_X`** — the only "includes" relation in the man page that pulls in
   `CAP_SEEK` *without* pulling in `CAP_READ`/`CAP_WRITE` (S1):

   > CAP\_MMAP\_X Permit [_mmap_(2)] with the PROT\_EXEC protection. This right includes the CAP\_SEEK right.

2. **The header splits `CAP_SEEK_TELL` (current-position only) out of `CAP_SEEK`** — and this symbol
   is *not* documented in `rights(4)`. In the FreeBSD 15.1 header (S9):

   ```c
   /* Allows for lseek(fd, 0, SEEK_CUR). */
   #define	CAP_SEEK_TELL		CAPRIGHT(0, 0x0000000000000004ULL)
   /* Allows for lseek(2). */
   #define	CAP_SEEK		(CAP_SEEK_TELL | 0x0000000000000008ULL)
   ```

   That is the design statement "querying the current offset is a distinct, weaker right than
   arbitrary seeking", and it is expressed as a bitmask inclusion rather than a prose sentence.
   **`CAP_SEEK_TELL` is NOT FOUND in `rights(4)`.** The nearest prose confirmation that plain
   sequential `read`/`write` do **not** by themselves require `CAP_SEEK` is the header's own
   one-line summaries of `CAP_READ` and `CAP_WRITE` (S9/S10):

   ```c
   /* Allows for openat(O_RDONLY), read(2), readv(2). */
   #define	CAP_READ		CAPRIGHT(0, 0x0000000000000001ULL)
   /* Allows for openat(O_WRONLY | O_APPEND), write(2), writev(2). */
   #define	CAP_WRITE		CAPRIGHT(0, 0x0000000000000002ULL)
   ```

3. **The 2010 paper** is stricter than today's FreeBSD and says the opposite composition — a
   `read` on the shared file offset required `CAP_SEEK` too (S12, §4 "Capabilities", p. 3):

   > We selected rights to align with logical methods on file descriptors: system calls implementing semantically identical operations require the same rights, and some calls may require multiple rights. For example, `pread` (read to memory) and `preadv` (read to a memory vector) both require `CAP_READ` in a capability's rights mask, and `read` (read bytes using the file offset) requires `CAP_READ | CAP_SEEK` in a capability's rights mask.

   (Quote recovered from the PDF text layer; the PDF encodes `fi`/`ff` ligatures as single codes, so
   "file" appears as "le" in raw extraction. The sentence is verbatim otherwise.)

---

## 3. Are `CAP_RENAMEAT_SOURCE` / `CAP_RENAMEAT_TARGET` separate — and `CAP_LOOKUP`/`CAP_CREATE`/`CAP_DELETE`?

**`CAP_RENAMEAT_SOURCE` and `CAP_RENAMEAT_TARGET` are two distinct rights**, each carrying its own
bit, and each *including* `CAP_LOOKUP`. `rights(4)` (S1) — the two adjacent entries, verbatim,
including their warnings:

> CAP\_RENAMEAT\_SOURCE Permit [_renameat_(2)] on the source directory descriptor. This right includes the CAP\_LOOKUP right.
>
> 			  Warning: CAP\_RENAMEAT\_SOURCE makes it possible to move files to a directory for which file descriptors exist that have additional rights. For example, a file stored in a directory that does not allow CAP\_READ may be moved to another directory that does allow CAP\_READ, thereby granting read access to a file that is otherwise unreadable.
>
> CAP\_RENAMEAT\_TARGET Permit [_renameat_(2)] on the target directory descriptor. This right includes the CAP\_LOOKUP right.

Corroborated independently by the header's bit assignments (S9, `releng/15.1`) — different bits,
both OR-ing in `CAP_LOOKUP`:

```c
/* Allows for renameat(2) (source directory descriptor). */
#define	CAP_RENAMEAT_SOURCE	(CAP_LOOKUP | 0x0000000004000000ULL)
...
/* Allows for renameat(2) (target directory descriptor). */
#define	CAP_RENAMEAT_TARGET	(CAP_LOOKUP | 0x0000040000000000ULL)
```

**`CAP_LOOKUP` and `CAP_CREATE` are separate rights.** (S1)

> CAP\_LOOKUP Permit the file descriptor to be used as a starting directory for calls such as [_linkat_(2)], [_openat_(2)], and [_unlinkat_(2)].

> CAP\_CREATE Permit [_openat_(2)] with the O\_CREAT flag.

Header corroboration, distinct bits (S9):

```c
/* Allows for openat(O_CREAT). */
#define	CAP_CREATE		CAPRIGHT(0, 0x0000000000000040ULL)
/* Lookups - used to constrain *at() calls. */
#define	CAP_LOOKUP		CAPRIGHT(0, 0x0000000000000400ULL)
```

**`CAP_DELETE` does not exist** in FreeBSD Capsicum. **NOT FOUND** — there is no `CAP_DELETE`
identifier in `rights(4)` (S1) or in `sys/sys/capsicum.h` (S9/S10). Deletion is spelled
`CAP_UNLINKAT`; `renameat(2)`-over-existing-target deletion is attributed as follows (S1):

> CAP\_UNLINKAT Permit [_unlinkat_(2)] and [_renameat_(2)]. This right is only required for [_renameat_(2)] on the destination directory descriptor if the destination object already exists and will be removed by the rename. This right includes the CAP\_LOOKUP right.

The task also asks for a "table" for this item. `rights(4)` contains **no table** — it prints a
flat, alphabetically ordered definition list (verified against the full page text, S1). The
nearest thing to a mapping table is the header's `#define` block, reproduced in §4 and below.

---

## 4. Official mapping of syscalls/operations → required rights

**There is no tabular "syscall → rights" table in `rights(4)`.** The page's entire mapping content
is the per-right prose reproduced in §1. **NOT FOUND: a formal table in `rights(4)`.**

The authoritative machine-readable mapping is the `#define` block of `sys/sys/capsicum.h`. Below is
the **verbatim** `releng/15.1` index-0 block (S9) — this is the complete general-file-I/O, lookup,
VFS and socket mapping:

```c
/* INDEX 0 */

/*
 * General file I/O.
 */
/* Allows for openat(O_RDONLY), read(2), readv(2). */
#define	CAP_READ		CAPRIGHT(0, 0x0000000000000001ULL)
/* Allows for openat(O_WRONLY | O_APPEND), write(2), writev(2). */
#define	CAP_WRITE		CAPRIGHT(0, 0x0000000000000002ULL)
/* Allows for lseek(fd, 0, SEEK_CUR). */
#define	CAP_SEEK_TELL		CAPRIGHT(0, 0x0000000000000004ULL)
/* Allows for lseek(2). */
#define	CAP_SEEK		(CAP_SEEK_TELL | 0x0000000000000008ULL)
/* Allows for aio_read(2), pread(2), preadv(2). */
#define	CAP_PREAD		(CAP_SEEK | CAP_READ)
/*
 * Allows for aio_write(2), openat(O_WRONLY) (without O_APPEND), pwrite(2),
 * pwritev(2).
 */
#define	CAP_PWRITE		(CAP_SEEK | CAP_WRITE)
/* Allows for mmap(PROT_NONE). */
#define	CAP_MMAP		CAPRIGHT(0, 0x0000000000000010ULL)
/* Allows for mmap(PROT_READ). */
#define	CAP_MMAP_R		(CAP_MMAP | CAP_SEEK | CAP_READ)
/* Allows for mmap(PROT_WRITE). */
#define	CAP_MMAP_W		(CAP_MMAP | CAP_SEEK | CAP_WRITE)
/* Allows for mmap(PROT_EXEC). */
#define	CAP_MMAP_X		(CAP_MMAP | CAP_SEEK | 0x0000000000000020ULL)
/* Allows for mmap(PROT_READ | PROT_WRITE). */
#define	CAP_MMAP_RW		(CAP_MMAP_R | CAP_MMAP_W)
/* Allows for mmap(PROT_READ | PROT_EXEC). */
#define	CAP_MMAP_RX		(CAP_MMAP_R | CAP_MMAP_X)
/* Allows for mmap(PROT_WRITE | PROT_EXEC). */
#define	CAP_MMAP_WX		(CAP_MMAP_W | CAP_MMAP_X)
/* Allows for mmap(PROT_READ | PROT_WRITE | PROT_EXEC). */
#define	CAP_MMAP_RWX		(CAP_MMAP_R | CAP_MMAP_W | CAP_MMAP_X)
/* Allows for openat(O_CREAT). */
#define	CAP_CREATE		CAPRIGHT(0, 0x0000000000000040ULL)
/* Allows for openat(O_EXEC) and fexecve(2) in turn. */
#define	CAP_FEXECVE		CAPRIGHT(0, 0x0000000000000080ULL)
/* Allows for openat(O_SYNC), openat(O_FSYNC), fsync(2), aio_fsync(2). */
#define	CAP_FSYNC		CAPRIGHT(0, 0x0000000000000100ULL)
/* Allows for openat(O_TRUNC), ftruncate(2). */
#define	CAP_FTRUNCATE		CAPRIGHT(0, 0x0000000000000200ULL)

/* Lookups - used to constrain *at() calls. */
#define	CAP_LOOKUP		CAPRIGHT(0, 0x0000000000000400ULL)

/* VFS methods. */
/* Allows for fchdir(2). */
#define	CAP_FCHDIR		CAPRIGHT(0, 0x0000000000000800ULL)
/* Allows for fchflags(2). */
#define	CAP_FCHFLAGS		CAPRIGHT(0, 0x0000000000001000ULL)
/* Allows for fchflags(2) and chflagsat(2). */
#define	CAP_CHFLAGSAT		(CAP_FCHFLAGS | CAP_LOOKUP)
/* Allows for fchmod(2). */
#define	CAP_FCHMOD		CAPRIGHT(0, 0x0000000000002000ULL)
/* Allows for fchmod(2) and fchmodat(2). */
#define	CAP_FCHMODAT		(CAP_FCHMOD | CAP_LOOKUP)
/* Allows for fchown(2). */
#define	CAP_FCHOWN		CAPRIGHT(0, 0x0000000000004000ULL)
/* Allows for fchown(2) and fchownat(2). */
#define	CAP_FCHOWNAT		(CAP_FCHOWN | CAP_LOOKUP)
/* Allows for fcntl(2). */
#define	CAP_FCNTL		CAPRIGHT(0, 0x0000000000008000ULL)
/*
 * Allows for flock(2), openat(O_SHLOCK), openat(O_EXLOCK),
 * fcntl(F_SETLK_REMOTE), fcntl(F_SETLKW), fcntl(F_SETLK), fcntl(F_GETLK).
 */
#define	CAP_FLOCK		CAPRIGHT(0, 0x0000000000010000ULL)
/* Allows for fpathconf(2). */
#define	CAP_FPATHCONF		CAPRIGHT(0, 0x0000000000020000ULL)
/* Allows for UFS background-fsck operations. */
#define	CAP_FSCK		CAPRIGHT(0, 0x0000000000040000ULL)
/* Allows for fstat(2). */
#define	CAP_FSTAT		CAPRIGHT(0, 0x0000000000080000ULL)
/* Allows for fstat(2), fstatat(2) and faccessat(2). */
#define	CAP_FSTATAT		(CAP_FSTAT | CAP_LOOKUP)
/* Allows for fstatfs(2). */
#define	CAP_FSTATFS		CAPRIGHT(0, 0x0000000000100000ULL)
/* Allows for futimens(2) and futimes(2). */
#define	CAP_FUTIMES		CAPRIGHT(0, 0x0000000000200000ULL)
/* Allows for futimens(2), futimes(2), futimesat(2) and utimensat(2). */
#define	CAP_FUTIMESAT		(CAP_FUTIMES | CAP_LOOKUP)
/* Allows for linkat(2) (target directory descriptor). */
#define	CAP_LINKAT_TARGET	(CAP_LOOKUP | 0x0000000000400000ULL)
/* Allows for mkdirat(2). */
#define	CAP_MKDIRAT		(CAP_LOOKUP | 0x0000000000800000ULL)
/* Allows for mkfifoat(2). */
#define	CAP_MKFIFOAT		(CAP_LOOKUP | 0x0000000001000000ULL)
/* Allows for mknodat(2). */
#define	CAP_MKNODAT		(CAP_LOOKUP | 0x0000000002000000ULL)
/* Allows for renameat(2) (source directory descriptor). */
#define	CAP_RENAMEAT_SOURCE	(CAP_LOOKUP | 0x0000000004000000ULL)
/* Allows for symlinkat(2). */
#define	CAP_SYMLINKAT		(CAP_LOOKUP | 0x0000000008000000ULL)
/*
 * Allows for unlinkat(2) and renameat(2) if destination object exists and
 * will be removed.
 */
#define	CAP_UNLINKAT		(CAP_LOOKUP | 0x0000000010000000ULL)

/* Socket operations. */
/* Allows for accept(2) and accept4(2). */
#define	CAP_ACCEPT		CAPRIGHT(0, 0x0000000020000000ULL)
/* Allows for bind(2). */
#define	CAP_BIND		CAPRIGHT(0, 0x0000000040000000ULL)
/* Allows for connect(2). */
#define	CAP_CONNECT		CAPRIGHT(0, 0x0000000080000000ULL)
/* Allows for getpeername(2). */
#define	CAP_GETPEERNAME		CAPRIGHT(0, 0x0000000100000000ULL)
/* Allows for getsockname(2). */
#define	CAP_GETSOCKNAME		CAPRIGHT(0, 0x0000000200000000ULL)
/* Allows for getsockopt(2). */
#define	CAP_GETSOCKOPT		CAPRIGHT(0, 0x0000000400000000ULL)
/* Allows for listen(2). */
#define	CAP_LISTEN		CAPRIGHT(0, 0x0000000800000000ULL)
/* Allows for sctp_peeloff(2). */
#define	CAP_PEELOFF		CAPRIGHT(0, 0x0000001000000000ULL)
#define	CAP_RECV		CAP_READ
#define	CAP_SEND		CAP_WRITE
/* Allows for setsockopt(2). */
#define	CAP_SETSOCKOPT		CAPRIGHT(0, 0x0000002000000000ULL)
/* Allows for shutdown(2). */
#define	CAP_SHUTDOWN		CAPRIGHT(0, 0x0000004000000000ULL)

/* Allows for bindat(2) on a directory descriptor. */
#define	CAP_BINDAT		(CAP_LOOKUP | 0x0000008000000000ULL)
/* Allows for connectat(2) on a directory descriptor. */
#define	CAP_CONNECTAT		(CAP_LOOKUP | 0x0000010000000000ULL)

/* Allows for linkat(2) (source directory descriptor). */
#define	CAP_LINKAT_SOURCE	(CAP_LOOKUP | 0x0000020000000000ULL)
/* Allows for renameat(2) (target directory descriptor). */
#define	CAP_RENAMEAT_TARGET	(CAP_LOOKUP | 0x0000040000000000ULL)

/* Allows for fchroot(2). */
#define	CAP_FCHROOT		CAPRIGHT(0, 0x0000080000000000ULL)
```

And the §2-relevant "operations that require no capability at all" (S9/S10):

```c
/*
 * Possible rights on capabilities.
 *
 * Notes:
 * Some system calls don't require a capability in order to perform an
 * operation on an fd.  These include: close, dup, dup2.
 *
 * sendfile is authorized using CAP_READ on the file and CAP_WRITE on the
 * socket.
 *
 * mmap() and aio*() system calls will need special attention as they may
 * involve reads or writes depending a great deal on context.
 */
```

The `/usr/include/sys/capsicum.h` inclusion relation shows where the type-scoped constants live
(S10): `#include <sys/caprights.h>` (the `cap_rights_t` type), `#include <sys/file.h>`,
`#include <sys/fcntl.h>`.

---

## 5. `cap_enter(2)` semantics: what capability mode forbids, `ECAPMODE`, `cap_getmode(2)`

### 5a. What capability mode forbids (S2, verbatim)

> cap\_enter() places the current process into capability mode, a mode of execution in which processes may only issue system calls operating on file descriptors or reading limited global system state. Access to global name spaces, such as file system or IPC name spaces, is prevented. If the process is already in a capability mode sandbox, the system call is a no-op. Future process descendants created with fork(2) or pdfork(2) will be placed in capability mode from inception.

> When combined with cap\_rights\_limit(2), cap\_ioctls\_limit(2), cap\_fcntls\_limit(2), cap\_enter() may be used to create kernel-enforced sandboxes in which appropriately-crafted applications or application components may be run.

`capsicum(4)` (S4) describes the two primitives and what is *constrained* rather than removed:

> Capsicum provides two core kernel primitives:
>
> capability mode
> 	     A process mode, entered by invoking cap_enter(2), in which access to global OS namespaces (such as the file system and PID namespaces) is restricted; only explicitly delegated rights, referenced by memory mappings or file descriptors, may be used. Once set, the flag is inherited by future children processes, and may not be cleared.
>
> 	     Access to system calls in capability mode is restricted: some system calls requiring global namespace access are unavailable, while others are constrained. For instance, sysctl(2) can be used to query process-local information such as address space layout, but also to monitor a system's network connections. sysctl(2) is constrained by explicitly marking ~60 of over 15000 parameters as permitted in capability mode; all others are denied.
>
> 	     The system calls which require constraints are sysctl(2), shm_open(2) (which is permitted to create anonymous memory objects but not named ones) and the openat(2) family of system calls. The openat(2) calls already accept a file descriptor argument as the directory to perform the open(2), rename(2), etc. relative to; in capability mode the openat(2) family of system calls are constrained so that they can only operate on objects under the provided file descriptor.
>
> capabilities
> 	     Limit operations that can be called on file descriptors. For example, a file descriptor returned by open(2) may be refined using cap_rights_limit(2) so that only read(2) and write(2) can be called, but not fchmod(2). The complete list of the capability rights can be found in the rights(4) manual page.

Note the source page contains the typo "aundera" for "under a"; the rest is verbatim.

### 5b. The exact `ECAPMODE` errno text (S8, `intro(2)` errno list)

> 94 ECAPMODE Not permitted in capability mode.  The system call or operation is not permitted for capability mode processes.

The companion errno used for right violations (S8):

> 93 ENOTCAPABLE Capabilities insufficient.  An operation on a capability file descriptor requires greater privilege than the capability allows.

### 5c. Which syscalls fail — and where `ECAPMODE` comes from

`cap_enter(2)`'s own `ERRORS` section lists **only** `ENOSYS` and `EFAULT`; it does **not**
enumerate the forbidden syscalls (S2):

> The cap\_enter() and cap\_getmode() system calls will fail if:
>
>      [ENOSYS]		The running kernel was compiled without options CAPABILITY\_MODE.
>
> The cap\_getmode() system call may also return the following error:
>
>      [EFAULT]		Pointer _modep_ points outside the process's allocated address space.

The general syscall gate is in `sys/kern/subr_syscall.c`, `releng/15.1` — syscalls not flagged
`SYF_CAPENABLED` fail with `ECAPMODE` (S13):

```c
#ifdef CAPABILITY_MODE
	/*
	 * In capability mode, we only allow access to system calls
	 * flagged with SYF_CAPENABLED.
	 */
	if ((se->sy_flags & SYF_CAPENABLED) == 0) {
		if (CAP_TRACING(td))
			ktrcapfail(CAPFAIL_SYSCALL, NULL);
		if (IN_CAPABILITY_MODE(td)) {
			td->td_errno = error = ECAPMODE;
			goto retval;
		}
	}
#endif
```

The flag itself (S15, `sys/sys/sysent.h`):

```c
/*
 * A system call is permitted in capability mode.
 */
#define	SYF_CAPENABLED	0x00000001
```

The per-syscall tags live in `sys/kern/syscalls.master` as `CAPENABLED` in the flags column; e.g.
the Capsicum syscalls themselves (S17):

```
515	AUE_CAP_RIGHTS_GET	STD|CAPENABLED {
516	AUE_CAP_ENTER	STD|CAPENABLED {
517	AUE_CAP_GETMODE	STD|CAPENABLED {
533	AUE_CAP_RIGHTS_LIMIT	STD|CAPENABLED {
534	AUE_CAP_IOCTLS_LIMIT	STD|CAPENABLED {
535	AUE_CAP_IOCTLS_GET	STD|CAPENABLED {
536	AUE_CAP_FCNTLS_LIMIT	STD|CAPENABLED {
537	AUE_CAP_FCNTLS_GET	STD|CAPENABLED {
```

Name-lookup enforcement — the specific path-resolution failures, from `sys/kern/vfs_lookup.c`,
`releng/15.1` (S14):

```c
#ifdef CAPABILITY_MODE
	/*
	 * In capability mode, lookups must be restricted to happen in
	 * the subtree with the root specified by the file descriptor:
	 * - The root must be real file descriptor, not the pseudo-descriptor
	 *   AT_FDCWD.
	 * - The passed path must be relative and not absolute.
	 * - If lookup_cap_dotdot is disabled, path must not contain the
	 *   '..' components.
	 * - If lookup_cap_dotdot is enabled, we verify that all '..'
	 *   components lookups result in the directories which were
	 *   previously walked by us, which prevents an escape from
	 *   the relative root.
	 */
	if ((cnp->cn_flags & NOCAPCHECK) == 0) {
		if (CAP_TRACING(td)) {
			ndp->ni_lcf |= NI_LCF_STRICTREL_KTR;
			if (ndp->ni_dirfd == AT_FDCWD)
				NI_CAP_VIOLATION(ndp, "AT_FDCWD");
		}
		if (IN_CAPABILITY_MODE(td)) {
			ndp->ni_lcf |= NI_LCF_STRICTREL;
			ndp->ni_resflags |= NIRES_STRICTREL;
			if (ndp->ni_dirfd == AT_FDCWD)
				return (ECAPMODE);
		}
	}
#endif
```

The paper states the same three restrictions from the design side (S12):

> The `*at` system calls begin relative lookups for file operations with the directory descriptor; we disallow some cases when a capability is passed: absolute paths, paths containing ".." components, and `AT_FDCWD`, which requests a lookup relative to the current working directory.

The paper also documents the general-check mechanism, `fget`, and its error (S12):

> Similarly, capability rights are checked by the kernel function `fget`, which converts a numeric descriptor into a `struct file` reference. We have added a new `rights` argument, allowing callers to declare what capability rights are required to perform the current operation. If the file descriptor is a raw UNIX descriptor, or wrapped by a capability with sufficient rights, the operation succeeds. Otherwise, `ENOTCAPABLE` is returned. Changing the signature of `fget` allows us to use the compiler to detect missed code paths, providing greater assurance that all cases have been handled.

### 5d. How `cap_getmode(2)` reports it (S2)

> cap\_getmode() returns a flag indicating whether or not the process is in a capability mode sandbox.

> The cap\_enter() and cap\_getmode() functions return the value 0 if successful; otherwise the value -1 is returned and the global variable errno is set to indicate the error.
>
> When the process is in capability mode, cap\_getmode() sets the flag to a non-zero value. A zero value means the process is not in capability mode.

Kernel implementation (S16, `sys/kern/sys_capability.c`, `releng/15.1`):

```c
int
sys_cap_getmode(struct thread *td, struct cap_getmode_args *uap)
{
	u_int i;

	i = IN_CAPABILITY_MODE(td) ? 1 : 0;
	return (copyout(&i, uap->modep, sizeof(i)));
}
```

and `cap_enter` itself, showing the mode is a credential flag and idempotent (S16):

```c
int
sys_cap_enter(struct thread *td, struct cap_enter_args *uap)
{
	...
	if (IN_CAPABILITY_MODE(td))
		return (0);

	newcred = crget();
	p = td->td_proc;
	PROC_LOCK(p);
	oldcred = crcopysafe(p, newcred);
	newcred->cr_flags |= CRED_FLAG_CAPMODE;
	proc_set_cred(p, newcred);
	PROC_UNLOCK(p);
	crfree(oldcred);
	return (0);
}
```

with `#define IN_CAPABILITY_MODE(td) (((td)->td_ucred->cr_flags & CRED_FLAG_CAPMODE) != 0)`
(S9/S10, `sys/sys/capsicum.h`).

Runtime diagnostic hook (S2):

> If the kern.trap_enotcap sysctl MIB is set to a non-zero value, then for any process executing in a capability mode sandbox, any syscall which results in either an ENOTCAPABLE or ECAPMODE error also generates the synchronous SIGTRAP signal to the thread on the syscall return. On signal delivery, the si_errno member of the siginfo signal handler parameter is set to the syscall error value, and the si_code member is set to TRAP_CAP.

---

## 6. Is `cap_rights_t` a fixed-width global bitmask shared by all fd types, or per-type?

**It is one global type shared by every capability-bearing file descriptor — but it is *not* a
single `uint64_t` bitmask.** In current FreeBSD it is a two-element array of `uint64_t`, with the
top two bits of element 0 encoding the array size:

`sys/sys/caprights.h` (S11), verbatim:

```c
/*
 * The top two bits in the first element of the cr_rights[] array contain
 * total number of elements in the array - 2. This means if those two bits are
 * equal to 0, we have 2 array elements.
 * The top two bits in all remaining array elements should be 0.
 * The next five bits contain array index. Only one bit is used and bit position
 * in this five-bits range defines array index. This means there can be at most
 * five array elements.
 */
#define	CAP_RIGHTS_VERSION_00	0
/*
#define	CAP_RIGHTS_VERSION_01	1
#define	CAP_RIGHTS_VERSION_02	2
#define	CAP_RIGHTS_VERSION_03	3
*/
#define	CAP_RIGHTS_VERSION	CAP_RIGHTS_VERSION_00

struct cap_rights {
	uint64_t	cr_rights[CAP_RIGHTS_VERSION + 2];
};

#ifndef	_CAP_RIGHTS_T_DECLARED
#define	_CAP_RIGHTS_T_DECLARED
typedef	struct cap_rights	cap_rights_t;
#endif
```

So the effective width today is `2 × 64 = 128` bits, of which the top 2 bits of word 0 are reserved
for the version/size, and within each right value 5 bits are the array index — `sys/sys/capsicum.h`
(S10):

```c
#define	CAPRIGHT(idx, bit)	((1ULL << (57 + (idx))) | (bit))

/*
 * The top 7 bits are reserved in all indices.
 *   Index 0 - 2 bit array size + 5 bit array element
 *   Index N - 2 bits of 0 + 5 bit array element
 */
#define	CAP_RESERVED		0xFE00000000000000ULL
```

**Shared by all fd types, not per-type.** The single `cap_rights_t` type is the same for files,
directories, sockets, process descriptors, kqueues, semaphores, etc.; `rights(4)` says the type
stores "list of capability rights" (S1), and `cap_rights_limit(2)` (S5) applies it uniformly to any
descriptor while only *reducing*:

> When a file descriptor is created by a function such as fhopen(2), kqueue(2), mq_open(2), open(2), pdfork(2), pipe(2), shm_open(2), socket(2) or socketpair(2), it is assigned all capability rights; for accept(2), accept4(2) or openat(2), it inherits capability rights from the "parent" file descriptor. Those rights can be reduced (but never expanded) by using the cap_rights_limit() system call. Once capability rights are reduced, operations on the file descriptor will be limited to those permitted by rights.

> [ENOTCAPABLE]	The _rights_ argument contains capability rights not present for the given file descriptor. Capability rights list can only be reduced, never expanded.

What *is* per-type is which rights a given descriptor kind can meaningfully hold and which the
kernel permits to be set (the `ENOTCAPABLE` check above; and `capsicum(4)`'s `cap_fcntls_limit(2)` /
`cap_ioctls_limit(2)` refinements). The rights **namespace**, however, is one global one — that is
why the man page says the rights are "not simple bitmasks (and cannot be bitwise-ORed together)"
(S1): composite rights such as `CAP_PREAD = CAP_READ | CAP_SEEK` are macros over the shared
namespace, and the individual `CAP_*` values themselves are `(index|bit)` tagged values, not bare
bit positions (S10: `#define CAPRIGHT(idx, bit) ((1ULL << (57 + (idx))) | (bit))`).

The paper frames the same design decision — one rights mask per capability, "roughly 60" of them,
chosen by analogy with logical fd methods rather than by object class (S12):

> There are roughly 60 possible mask rights on each capability, striking a balance between message-passing (two rights: send and receive), and MAC systems (hundreds of access control checks). We selected rights to align with logical methods on file descriptors: system calls implementing semantically identical operations require the same rights, and some calls may require multiple rights.

> The `cap_new` system call creates a new capability given an existing file descriptor and a mask of rights; if the original descriptor is a capability, the requested rights must be a subset of the original rights.

> Capabilities can wrap any type of file descriptor including directories, which can then be passed as arguments to `openat` and related system calls.

---

## Appendix A — Method and gaps

- Man pages were fetched with `&format=ascii` from `man.freebsd.org` pinned to
  `manpath=FreeBSD+15.1-RELEASE+and+Ports.quarterly`; the HTML rendering of `rights(4)` was also
  retrieved. Both agree on the rights list.
- `sys/sys/capsicum.h` was retrieved from both `releng/15.1` (S9) and `main` (S10). The rights in
  §1 are the ones `rights(4)` (15.1) prints; §1h lists the `main`-only additions.
- The paper PDF (`Watson.pdf`, 21 pp.) was fetched and its text layer extracted locally
  (`notes/research/capsicum-2010.pdf`, `notes/research/capsicum-2010.txt`). Ligature codes
  (`fi`/`ff`) are single bytes in the PDF; quotes above restore them.
- **NOT FOUND** in any primary source consulted:
  1. A tabular syscall→rights mapping inside `rights(4)` itself.
  2. Any right named `CAP_DELETE`.
  3. Any per-object-type `cap_rights_t` variant or per-type rights namespace — the type is single
     and global (see §6).
  4. `CAP_SEEK_TELL` documented in `rights(4)` (it exists only in the header, S9/S10).
  5. A prose statement in `rights(4)`/`cap_rights_init(3)` phrased exactly as "read/write implicitly
     allow seeking to the current position"; the closest primary statements are the
     `CAP_SEEK_TELL`/`CAP_SEEK`/`CAP_READ`/`CAP_WRITE` header definitions and the `read`-requires-
     `CAP_READ | CAP_SEEK` sentence in the 2010 paper (§2).
  6. `CAP_PDDUPFD`, `CAP_PTRACE`, `CAP_POLL_EVENT` in `rights(4)` (header-only, §1h).
