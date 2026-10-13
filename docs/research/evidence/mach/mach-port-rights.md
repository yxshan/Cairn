# Mach port rights (`send` / `receive` / `send-once`) — capability "object type × rights" reference

Primary-source research note. Every claim below is followed by a **verbatim quote** and the
**exact URL** it came from. Where a claim could not be confirmed in a primary source it is
marked **NOT FOUND**. Nothing here is quoted from a secondary write-up.

Sources actually fetched (all retrieved 2026-10-11):

| # | Source | URL |
|---|---|---|
| S1 | **Mach 3 Kernel Principles**, Keith Loepere, Open Software Foundation & Carnegie Mellon University, NORMA-MK12: July 15, 1992 — PostScript, 584,611 bytes, SHA-256 `34bd4eebdf165cd93a91f8fc7dc26283107668e2b202215ddd4a521f5af59a52` | <https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps> |
| S2 | **Mach 3 Kernel Interfaces**, Keith Loepere (Editor), OSF & CMU, NORMA-MK12: July 15, 1992 — `compress`-ed PostScript, 528,725 bytes; decompressed 1,660,399 bytes, SHA-256 `4c31430067a636f4005a2ea55546bbc4feaaee12fb9160ed5f911418fd707e71` | <https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z> |
| S3 | **The GNU Mach Reference Manual**, edition 0.4, 13 November 2008, for GNU Mach 1.3.99 — §4 IPC | <https://www.gnu.org/software/hurd/gnumach-doc/> |
| S3a | GNU Mach manual, §4.1 Major Concepts | <https://www.gnu.org/software/hurd/gnumach-doc/Major-Concepts.html> |
| S3b | GNU Mach manual, §4.2.1 Mach Message Call | <https://www.gnu.org/software/hurd/gnumach-doc/Mach-Message-Call.html> |
| S3c | GNU Mach manual, §4.2.3 Exchanging Port Rights | <https://www.gnu.org/software/hurd/gnumach-doc/Exchanging-Port-Rights.html> |
| S3d | GNU Mach manual, §4.3.3 Port Names | <https://www.gnu.org/software/hurd/gnumach-doc/Port-Names.html> |
| S3e | GNU Mach manual, §4.3.4 Port Rights | <https://www.gnu.org/software/hurd/gnumach-doc/Port-Rights.html> |
| S3f | GNU Mach manual, §4.3.5 Ports and other Tasks | <https://www.gnu.org/software/hurd/gnumach-doc/Ports-and-other-Tasks.html> |
| S3g | GNU Mach manual, §4.3.7 Port Sets | <https://www.gnu.org/software/hurd/gnumach-doc/Port-Sets.html> |
| S4 | GNU Mach source, `include/mach/port.h` | <https://cgit.git.savannah.gnu.org/cgit/hurd/gnumach.git/plain/include/mach/port.h> |
| S5 | GNU Mach source, `include/mach/message.h` | <https://cgit.git.savannah.gnu.org/cgit/hurd/gnumach.git/plain/include/mach/message.h> |
| S6 | Apple XNU, `osfmk/mach/port.h`, branch `main` (repo `apple-oss-distributions/xnu`) | <https://cdn.jsdelivr.net/gh/apple-oss-distributions/xnu@main/osfmk/mach/port.h> |
| S7 | Apple XNU, `osfmk/mach/message.h`, branch `main` | <https://cdn.jsdelivr.net/gh/apple-oss-distributions/xnu@main/osfmk/mach/message.h> |

## Availability notes on the named URLs

- `https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/` — **works** (HTTP 200). The OSF
  directory listing is at
  <https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/> and contains `kernel_principles.ps`
  (571 K), `kernel_interface.ps` (1.6 M, 1992) and `kernel_interface.Z` (516 K, 1993). S1 and S2
  above are the real OSF/CMU copies; S2 was fetched as the `.Z` and decompressed locally.
- `https://github.com/apple-oss-distributions/xnu/blob/main/osfmk/mach/port.h` — **HTTP 503**
  ("The Unicorns have taken over") at fetch time, and `raw.githubusercontent.com` was not
  resolvable from this machine (blocked). S6/S7 were fetched through the jsDelivr GitHub mirror of
  the same repository/paths, which is the artifact quoted below. The canonical upstream paths are
  `osfmk/mach/port.h` and `osfmk/mach/message.h` in `apple-oss-distributions/xnu`.
- `https://opensource.apple.com/source/xnu/...` — **HTTP 404**; Apple's old `/source/` tree is no
  longer served at those paths.
- The GNU Mach PDF form of S3 also exists: <https://www.gnu.org/software/hurd/gnumach-doc/mach.pdf>.

## Text-extraction caveat for S1/S2

S1/S2 are FrameMaker-generated PostScript with no PDF/text twin on the CMU server, so the quotes
below were extracted from the PostScript text operators (fragments re-assembled by text baseline;
the source's `\321`/`\322`/`\323`/`\325` octals are the em dash `—` and curly quotes, and
`\336`/`\337` are the `fi`/`fl` ligatures, which are rendered as `fi`/`fl` below). Wording, spelling
and punctuation are the document's; only line wrapping was folded. Page numbers cited for S1/S2 are
the document's own table-of-contents/page-footer numbers.

---

## 1. Definitions: send right, receive right, send-once right

### 1.1 The three rights, from Mach 3 Kernel Principles

*Claim:* Mach 3 Kernel Principles defines exactly three port rights and gives each a one-line
definition; the send-once right "self-destructs after the message is sent".

> A port can only be accessed via a port right. A port right is an entity that indicates the right
> to access a specific port in a specific way. In this context, there are three types of port
> rights:
> receive right — Allows the holder to receive messages from the associated port.
> send right — Allows the holder to send messages to the associated port.
> send-once right — Allows the holder to send a single message to the associated port. The right
> self-destructs after the message is sent.

— S1, Chapter 2 "Architectural Model", §Port Rights (p. 12; the contents list reads "Port Rights. . . 12")
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

The same three definitions recur in Chapter 3 (there with a typo, "their are three types") and are
followed by the security statement:

> Port rights are a secure, location independent way of identifying ports. These rights are kernel
> protected entities; clients manipulate port rights only via port names they have to these rights.

— S1, Chapter 3 §Port Rights (p. 31)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

### 1.2 The same three rights, from Mach 3 Kernel Interfaces

*Claim:* the kernel-interface document names the same three "basic kinds of rights" and states the
dead-name rule.

> There are three basic kinds of rights: receive rights, send rights and send-once rights. A port
> name can name any of these types of rights, a port-set, be a dead name, or name nothing. Dead
> names are not capabilities. They act as place-holders to prevent a name from being otherwise
> used.

— S2, §Port Rights (p. 9)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

*Claim:* send rights and dead names may carry several user references; a send-once right never can,
and each send-once right gets its own name.

> A port is destroyed, or dies, when its receive right is de-allocated. When a port dies, send and
> send-once rights for the port turn into dead names. Any messages queued at the port are
> destroyed, which de-allocates the port rights and out-of-line memory in the messages.
>
> Tasks may hold multiple user-references for send rights and dead names. When a task receives a
> send right which it already holds, the kernel increments the right's user-reference count. When a
> task de-allocates a send right, the kernel decrements its user-reference count, and the task only
> loses the send right when the count goes to zero.
>
> Send-once rights always have a user-reference count of one, although a port can have multiple
> send-once rights, because each send-once right held by a task has a different name. In contrast,
> when a task holds send rights or a receive right for a port, the rights share a single name.

— S2, §Port Rights (p. 9)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

### 1.3 The same rights, from the GNU Mach Reference Manual

*Claim:* GNU Mach's manual states the rights "grant the ability" and counts five kinds including
port-set rights and dead names.

> Ports hold a queue of messages. Tasks operate on a port to send and receive messages by
> exercising capabilities for the port. Multiple tasks can hold send capabilities, or rights, for a
> port. Tasks can also hold send-once rights, which grant the ability to send a single message.
> Only one task can hold the receive capability, or receive right, for a port. Port rights can be
> transferred between tasks via messages.

— S3a, §4.1 Major Concepts
<https://www.gnu.org/software/hurd/gnumach-doc/Major-Concepts.html>

> There are five basic kinds of rights: receive rights, send rights, send-once rights, port-set
> rights, and dead names. Dead names are not capabilities. They act as place-holders to prevent a
> name from being otherwise used.

— S3c, §4.2.3 Exchanging Port Rights
<https://www.gnu.org/software/hurd/gnumach-doc/Exchanging-Port-Rights.html>

> A port is destroyed, or dies, when its receive right is deallocated. When a port dies, send and
> send-once rights for the port turn into dead names. Any messages queued at the port are
> destroyed, which deallocates the port rights and out-of-line memory in the messages.
>
> Tasks may hold multiple user-references for send rights and dead names. When a task receives a
> send right which it already holds, the kernel increments the right's user-reference count. When a
> task deallocates a send right, the kernel decrements its user-reference count, and the task only
> loses the send right when the count goes to zero.
>
> Send-once rights always have a user-reference count of one, although a port can have multiple
> send-once rights, because each send-once right held by a task has a different name. In contrast,
> when a task holds send rights or a receive right for a port, the rights share a single name.

— S3c, §4.2.3 Exchanging Port Rights
<https://www.gnu.org/software/hurd/gnumach-doc/Exchanging-Port-Rights.html>

### 1.4 Port name space values, dead names

*Claim:* a port-name-space entry has four possible values, and a dead name is defined as "A right
was associated with this name, but the port to which the right referred has been destroyed".

> An entry in a port name space can have four possible values:
> MACH_PORT_NULL — No associated port right.
> MACH_PORT_DEAD — A right was associated with this name, but the port to which the right referred
> has been destroyed.
> a port right — A send-once, send or receive right for a port.
> a port set name — A name which acts like a receive right, but that allows receiving from multiple
> ports.

— S1, Chapter 2, §Port Name Space (p. 13; contents list reads "Port Name Space . . . 12")
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

*Claim:* the dead-name variant in Chapter 3 adds the reason the name is retained.

> MACH_PORT_DEAD — A right was associated with this name, but the port to which the right referred
> is now dead. The port name is kept in this state until explicit action is taken to avoid reusing
> this name before the client task understands what happened.

— S1, Chapter 3, §Port Name Space (p. 33)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

*Claim:* a dead name's reference count reflects the send/send-once references that used to exist.

> A name becomes dead when its associated port is destroyed. (It follows that a task holding a
> dead name cannot be holding a receive right under that name as well.) The dead name only has a
> non-zero reference count for the number of send or send-once references previously held by that
> name.

— S1, Chapter 3, §Port Name Space (p. 33)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

*Claim:* `mach_port_deallocate`, the "safe" decrement, works on send, send-once **and** dead-name
rights (i.e. dead name is a first-class right type for that call).

> The mach_port_deallocate function releases a user reference for a right. It is an alternate form
> of mach_port_mod_refs that allows a task to release a user reference for a send or send-once
> right without failing if the port has died and the right is now actually a dead name.

— S2, `mach_port_deallocate` (p. 39)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

### 1.5 Port sets

*Claim:* a port set is a set of ports treated as a unit on receive and holds receive rights.

> A port set is a set of ports which can be treated as a single unit when receiving a message. A
> mach_msg receive operation is allowed against a port name that either names a receive right, or a
> port set. A port set contains a collection of receive rights. When a receive operation is
> performed against a port set, a message will be received at random from one of the ports in the
> set (the first to have a message, if only one port has a message queued). Each of the receive
> rights in the set has its own name, and the set has its own name. A receive against a port set
> reports the name of the receive right whose port provided the message. A receive right can belong
> to only one port set. A task may not directly receive from a receive right that is in a port set.

— S1, Chapter 3, §Port Sets (p. 35)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

*Claim:* the port-set right is part of the same name space as port rights, and cannot be sent in a
message.

> Tasks manipulate port sets with a capability, or port-set right, which is taken from the same
> space as the port capabilities. The port-set right may not be transferred in a message.

— S3a, §4.1 Major Concepts
<https://www.gnu.org/software/hurd/gnumach-doc/Major-Concepts.html>

> A port set is created with port_name_space [port_name]mach_port_allocate or port_name_space
> [port_name]mach_port_allocate_name. It is destroyed by port_name_space
> [port_name]mach_port_destroy or port_name_space [port_name] mach_port_deallocate.
>
> Manipulations of port sets is done with port_name_space [port_name]mach_port_move_member. This
> call can add a member to a set, remove it from a set, or move it from one set to another.

— S1, Chapter 3, §Port Sets (p. 35)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

### 1.6 The `MACH_PORT_RIGHT_*` enum in `mach/port.h`

*Claim:* the right kinds are an enumeration with consecutive integer values 0..4 (GNU Mach) /
0..6 (XNU), and the header's own comment says the `MACH_PORT_RIGHT_*` values are used "to specify a
particular right to act upon", while a **different** set of macros (`MACH_PORT_TYPE_*`) provides
the bitmask view.

```c
/*
 *  These are the different rights a task may have.
 *  The MACH_PORT_RIGHT_* definitions are used as arguments
 *  to mach_port_allocate, mach_port_get_refs, etc, to specify
 *  a particular right to act upon.  The mach_port_names and
 *  mach_port_type calls return bitmasks using the MACH_PORT_TYPE_*
 *  definitions.  This is because a single name may denote
 *  multiple rights.
 */

typedef natural_t mach_port_right_t;

#define MACH_PORT_RIGHT_SEND		((mach_port_right_t) 0)
#define MACH_PORT_RIGHT_RECEIVE		((mach_port_right_t) 1)
#define MACH_PORT_RIGHT_SEND_ONCE	((mach_port_right_t) 2)
#define MACH_PORT_RIGHT_PORT_SET	((mach_port_right_t) 3)
#define MACH_PORT_RIGHT_DEAD_NAME	((mach_port_right_t) 4)
#define MACH_PORT_RIGHT_NUMBER		((mach_port_right_t) 5)
```

— S4, `include/mach/port.h`
<https://cgit.git.savannah.gnu.org/cgit/hurd/gnumach.git/plain/include/mach/port.h>

*Claim:* Apple's XNU header carries the identical comment and the same 0..4 values (plus an obsolete
`MACH_PORT_RIGHT_LABELH` = 5 and `MACH_PORT_RIGHT_NUMBER` = 6).

```c
/*
 *  These are the different rights a task may have for a port.
 *  The MACH_PORT_RIGHT_* definitions are used as arguments
 *  to mach_port_allocate, mach_port_get_refs, etc, to specify
 *  a particular right to act upon.  The mach_port_names and
 *  mach_port_type calls return bitmasks using the MACH_PORT_TYPE_*
 *  definitions.  This is because a single name may denote
 *  multiple rights.
 */

typedef natural_t mach_port_right_t;

#define MACH_PORT_RIGHT_SEND            ((mach_port_right_t) 0)
#define MACH_PORT_RIGHT_RECEIVE         ((mach_port_right_t) 1)
#define MACH_PORT_RIGHT_SEND_ONCE       ((mach_port_right_t) 2)
#define MACH_PORT_RIGHT_PORT_SET        ((mach_port_right_t) 3)
#define MACH_PORT_RIGHT_DEAD_NAME       ((mach_port_right_t) 4)
#define MACH_PORT_RIGHT_LABELH          ((mach_port_right_t) 5) /* obsolete right */
#define MACH_PORT_RIGHT_NUMBER          ((mach_port_right_t) 6) /* right not implemented */
```

— S6, `osfmk/mach/port.h`
<https://cdn.jsdelivr.net/gh/apple-oss-distributions/xnu@main/osfmk/mach/port.h>

*Claim:* the bitmask is a derived encoding — bit `right + 16` — used only for the reporting calls
(this exact spelling is the `XNU_KERNEL_PRIVATE` branch of the header; the non-kernel branch is the
equivalent `((mach_port_type_t)(((mach_port_type_t) 1) << ((right) + ((mach_port_right_t) 16))))`):

```c
#define MACH_PORT_TYPE(right) ((1u) << ((right) + 16))
```

— S6, `osfmk/mach/port.h`
<https://cdn.jsdelivr.net/gh/apple-oss-distributions/xnu@main/osfmk/mach/port.h>

```c
#define MACH_PORT_NULL		0 /* works with both user and kernel ports */
#define MACH_PORT_DEAD		((mach_port_t) ~0)
#define MACH_PORT_NAME_NULL	((mach_port_name_t) 0)
#define MACH_PORT_NAME_DEAD	((mach_port_name_t) ~0)
```

— S4, `include/mach/port.h`
<https://cgit.git.savannah.gnu.org/cgit/hurd/gnumach.git/plain/include/mach/port.h>

*Claim:* the manual documents `mach_port_mod_refs` as taking one of exactly the five right values.

> The right argument takes the following values:
>
> -   `MACH_PORT_RIGHT_SEND`
> -   `MACH_PORT_RIGHT_RECEIVE`
> -   `MACH_PORT_RIGHT_SEND_ONCE`
> -   `MACH_PORT_RIGHT_PORT_SET`
> -   `MACH_PORT_RIGHT_DEAD_NAME`

— S3e, §4.3.4 Port Rights (`mach_port_mod_refs`)
<https://www.gnu.org/software/hurd/gnumach-doc/Port-Rights.html>

---

## 2. Stated design intent of the send-once right

### 2.1 It is the reply port right

*Claim:* the message header's local-port field is the "reply port" and *normally carries a
send-once right that the receiver will use to reply*. This is the closest thing to an explicit
statement of one-shot reply authorization in the primary sources.

> The msgh_remote_port field specifies the destination of the message.
> It must specify a valid send or send-once right for a port.
>
> The msgh_local_port field specifies a "reply port".  Normally,
> This field carries a send-once right that the receiver will use
> to reply to the message.  It may carry the values MACH_PORT_NULL,
> MACH_PORT_DEAD, a send-once right, or a send right.

— S5, `include/mach/message.h` (comment above `mach_msg_header_t`)
<https://cgit.git.savannah.gnu.org/cgit/hurd/gnumach.git/plain/include/mach/message.h>

The identical wording is in Apple's header:

> The msgh_local_port field specifies a "reply port".  Normally,
> This field carries a send-once right that the receiver will use
> to reply to the message.  It may carry the values MACH_PORT_NULL,
> MACH_PORT_DEAD, a send-once right, or a send right.

— S7, `osfmk/mach/message.h`
<https://cdn.jsdelivr.net/gh/apple-oss-distributions/xnu@main/osfmk/mach/message.h>

### 2.2 It guarantees exactly one message

*Claim:* the guarantee is stated as: one send-once right yields exactly one message — either a
message or a send-once notification if it is destroyed.

> Each send-once right generated guarantees the receipt of a single message, either a message sent
> to that send-once right or, if the send-once right is in any way destroyed, a send-once
> notification.

— S2, §Port Rights (p. 9)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

> A send-once right allows a single message to be sent via it. These rights are generated only from
> the receive right. A send-once right has the property that it guarantees that a message will
> result from it. In the normal case, a send-once right is consumed by using it as the destination
> port in a message; the right is (silently) destroyed when the message is received. The send-once
> right can be moved from task to task (other than being used as a destination right) until such
> time as it is consumed. If the right is destroyed in any way other than by using it to send a
> message, a send-once notification is sent to the port instead.

— S1, Chapter 3, §Port Rights (p. 31)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

*Claim:* a send-once right is therefore a one-shot capability that never blocks and cannot be lost
silently — the kernel forces the message in and tracks the right as outstanding.

> The message was being sent to a send-once right. These messages always forcibly queue.

— S1, Chapter 3, §Message Transmission (p. 35)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

> Note that a no-senders notification indicates the lack of extant send rights; there may still be
> outstanding send-once rights. A task can easily keep track of the send-once rights since every
> send-once right guarantees a message or send-once notification.

— S1, Chapter 3, §Port Name Space (p. 34)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

> If the destination port's queue is full, then several things can happen. If the message is sent
> to a send-once right (msgh_remote_port carries a send-once right), then the kernel ignores the
> queue limit and delivers the message.

— S2, §Message Send (p. 12)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

### 2.3 Send-once rights can only be created from the receive right

*Claim:* the right is derived from the receive right, like a send right, and cannot be copied from
another send-once right (you can only *move* one).

> MACH_MSG_TYPE_MAKE_SEND_ONCE
> The message will carry a send-once right, but the caller must supply a receive right. The
> send-once right is created from the receive right.
> Note that send once rights can only be created from the receive right.

— S2, §Port Rights (p. 10)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

> If right_type is MACH_MSG_TYPE_MAKE_SEND_ONCE or MACH_MSG_TYPE_MOVE_SEND_ONCE, then a send-once
> right is inserted. The name should be unused in the target. The target gains a send-once right.

— S2, `mach_port_insert_right` (p. 50)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

### 2.4 Why a port is one-directional in the first place

> A port is a unidirectional communication channel between a client who requests a service and a
> server who provides the service. (If a reply is to be provided to such a service request, a
> second port must be used.)

— S1, Chapter 2, §Elements (p. 9)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

> A message consists of a fixed sized header (mach_msg_header_t) followed by the data items
> contained in the message. The header specifies a port name for the port to which the message is
> sent, a port name for the port to which a reply is to be sent (if a reply is requested), the
> message size and operation code fields.

— S1, Chapter 3, §Messages (p. 30)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

### 2.5 NOT FOUND

- The literal phrases **"one-shot"**, **"one-shot authorization"** and **"capability"** applied to
  the send-once right as a *design rationale* do not occur in S1/S2. The rationale is stated only
  as (a) "guarantees the receipt of a single message" and (b) the reply-port sentence in
  `mach/message.h`. **NOT FOUND**: a sentence in S1 or S2 of the form "send-once rights exist so
  that a client can authorize exactly one reply".

---

## 3. Are port rights distinct right *kinds* rather than a bitmask?

**Yes — the primary sources define them as enumerated kinds, and explicitly describe the bitmask as
a separate, derived representation used only to report "what a single name denotes".**

Evidence 1 — the definitions enumerate kinds, not permission bits:

> There are three basic kinds of rights: receive rights, send rights and send-once rights. A port
> name can name any of these types of rights, a port-set, be a dead name, or name nothing.

— S2, §Port Rights (p. 9)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

> There are five basic kinds of rights: receive rights, send rights, send-once rights, port-set
> rights, and dead names.

— S3c, §4.2.3 Exchanging Port Rights
<https://www.gnu.org/software/hurd/gnumach-doc/Exchanging-Port-Rights.html>

Evidence 2 — the header's own comment distinguishes the right *enum* from the *type bitmask*:

> These are the different rights a task may have. The MACH_PORT_RIGHT_\* definitions are used as
> arguments to mach_port_allocate, mach_port_get_refs, etc, to specify a particular right to act
> upon. The mach_port_names and mach_port_type calls return bitmasks using the MACH_PORT_TYPE_\*
> definitions. This is because a single name may denote multiple rights.

— S4 and S6 (identical comment), `mach/port.h`
<https://cgit.git.savannah.gnu.org/cgit/hurd/gnumach.git/plain/include/mach/port.h> ·
<https://cdn.jsdelivr.net/gh/apple-oss-distributions/xnu@main/osfmk/mach/port.h>

Evidence 3 — a name maps to one right *kind* per reference count, and the kernel answers per-kind
queries; the bitmask only appears in the separate reporting call:

> If name denotes a right, but not the type of right specified, then zero is returned. Otherwise a
> positive number of user references is returned. Note that a name may simultaneously denote send
> and receive rights.

— S3e, §4.3.4 Port Rights (`mach_port_get_refs`)
<https://www.gnu.org/software/hurd/gnumach-doc/Port-Rights.html>

> The function `mach_port_type` returns information about task's rights for a specific name in its
> port name space. The returned ptype is a bitmask indicating what rights task holds for the port,
> port set or dead name.

— S3d, §4.3.3 Port Names (`mach_port_type`)
<https://www.gnu.org/software/hurd/gnumach-doc/Port-Names.html>

Evidence 4 — the per-right restrictions are kind-specific, not bit combinations (port sets, receive
rights and send-once rights get exactly one user reference; send rights and dead names do not):

> The number of user references for the right is changed by the amount delta, subject to the
> following restrictions: port sets, receive rights, and send-once rights may only have one user
> reference. The resulting number of user references can't be negative. If the resulting number of
> user references is zero, the effect is to deallocate the right. For dead names and send rights,
> there is an implementation-defined maximum number of user references.

— S3e, §4.3.4 Port Rights (`mach_port_mod_refs`)
<https://www.gnu.org/software/hurd/gnumach-doc/Port-Rights.html>

**Caveats / NOT FOUND:** No primary source states the negative proposition in so many words ("port
rights are *not* a bitmask of orthogonal permissions"). The claim rests on the enum definitions plus
the header comment that separates `MACH_PORT_RIGHT_*` (kind, used to "act upon" one right) from
`MACH_PORT_TYPE_*` (bitmask, used by `mach_port_names`/`mach_port_type` to report the — possibly
multiple — rights a single name denotes), and on `MACH_PORT_TYPE(right) ((1u) << ((right) + 16))`
showing the bit is synthesized from the kind index. Also note XNU adds kind 5/6 (`LABELH`
"obsolete right", `NUMBER` "right not implemented", both S6) and GNU Mach ends at
`MACH_PORT_RIGHT_NUMBER` = 5 (S4).

---

## 4. Meta-operations that copy / move / transfer rights

### 4.1 Message disposition types (`msgt_name`) — the copy/move/derive vocabulary

*Claim:* Mach's right-transfer vocabulary is a single byte-sized "disposition" chosen per port field
or per type descriptor. The canonical six, quoted from Mach 3 Kernel Interfaces:

> In a sent message, the following msgt_name values denote port rights:
> MACH_MSG_TYPE_MAKE_SEND
> The message will carry a send right, but the caller must supply a receive right. The send right is
> created from the receive right, and the receive right's make-send count is incremented.
> MACH_MSG_TYPE_COPY_SEND
> The message will carry a send right, and the caller should supply a send right. The user
> reference count for the supplied send right is not changed. The caller may also supply a dead
> name and the receiving task will get MACH_PORT_DEAD.
> MACH_MSG_TYPE_MOVE_SEND
> The message will carry a send right, and the caller should supply a send right. The user
> reference count for the supplied send right is decremented, and the right is destroyed if the
> count becomes zero. Unless a receive right remains, the name becomes available for recycling. The
> caller may also supply a dead name, which loses a user reference, and the receiving task will get
> MACH_PORT_DEAD.
> MACH_MSG_TYPE_MAKE_SEND_ONCE
> The message will carry a send-once right, but the caller must supply a receive right. The
> send-once right is created from the receive right.
> Note that send once rights can only be created from the receive right.
> MACH_MSG_TYPE_MOVE_SEND_ONCE
> The message will carry a send-once right, and the caller should supply a send-once right. The
> caller loses the supplied send-once right. The caller may also supply a dead name, which loses a
> user reference, and the receiving task will get MACH_PORT_DEAD.
> MACH_MSG_TYPE_MOVE_RECEIVE
> The message will carry a receive right, and the caller should supply a receive right. The caller
> loses the supplied receive right, but retains any send rights with the same name.

— S2, §Port Rights (pp. 10–11)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

The same six dispositions as the **receiving** side sees them:

> The following msgt_name values in a received message indicate that it carries port rights:
> MACH_MSG_TYPE_PORT_SEND
> This value is an alias for MACH_MSG_TYPE_MOVE_SEND. The message carried a send right. If the
> receiving task already has send and/or receive rights for the port, then that name for the port
> will be reused. Otherwise, the new right will have a new, previously unused, name. If the task
> already has send rights, it gains a user reference for the right (unless this would cause the
> user-reference count to overflow). Otherwise, it acquires send rights, with a user-reference
> count of one.
> MACH_MSG_TYPE_PORT_SEND_ONCE
> This value is an alias for MACH_MSG_TYPE_MOVE_SEND_ONCE. The message carried a send-once right.
> The right will have a new, previously unused, name.
> MACH_MSG_TYPE_PORT_RECEIVE
> This value is an alias for MACH_MSG_TYPE_MOVE_RECEIVE. The message carried a receive right. If the
> receiving task already has send rights for the port, then that name for the port will be reused.
> Otherwise, the right will have a new, previously unused, name. The make-send count and sequence
> number of the receive right are reset to zero, but the port retains other attributes like queued
> messages, extant send and send-once rights, and requests for port-destroyed and no-senders
> notifications.

— S2, §Port Rights (p. 11)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

GNU Mach's manual carries the same table with modernised prose:

> `MACH_MSG_TYPE_MAKE_SEND`
>
> The message will carry a send right, but the caller must supply a receive right. The send right is
> created from the receive right, and the receive right's make-send count is incremented.
>
> `MACH_MSG_TYPE_COPY_SEND`
>
> The message will carry a send right, and the caller should supply a send right. The user
> reference count for the supplied send right is not changed. The caller may also supply a dead
> name and the receiving task will get `MACH_PORT_DEAD`.
>
> `MACH_MSG_TYPE_MOVE_SEND`
>
> The message will carry a send right, and the caller should supply a send right. The user
> reference count for the supplied send right is decremented, and the right is destroyed if the
> count becomes zero. Unless a receive right remains, the name becomes available for recycling. The
> caller may also supply a dead name, which loses a user reference, and the receiving task will get
> `MACH_PORT_DEAD`.
>
> `MACH_MSG_TYPE_MAKE_SEND_ONCE`
>
> The message will carry a send-once right, but the caller must supply a receive right. The
> send-once right is created from the receive right.
>
> `MACH_MSG_TYPE_MOVE_SEND_ONCE`
>
> The message will carry a send-once right, and the caller should supply a send-once right. The
> caller loses the supplied send-once right. The caller may also supply a dead name, which loses a
> user reference, and the receiving task will get `MACH_PORT_DEAD`.
>
> `MACH_MSG_TYPE_MOVE_RECEIVE`
>
> The message will carry a receive right, and the caller should supply a receive right. The caller
> loses the supplied receive right, but retains any send rights with the same name.

— S3c, §4.2.3 Exchanging Port Rights
<https://www.gnu.org/software/hurd/gnumach-doc/Exchanging-Port-Rights.html>

The numeric values and the one-line "must hold" conditions from the headers:

```c
/*
 *  Values used when sending a port right.
 */

#define MACH_MSG_TYPE_MOVE_RECEIVE	16	/* Must hold receive rights */
#define MACH_MSG_TYPE_MOVE_SEND		17	/* Must hold send rights */
#define MACH_MSG_TYPE_MOVE_SEND_ONCE	18	/* Must hold sendonce rights */
#define MACH_MSG_TYPE_COPY_SEND		19	/* Must hold send rights */
#define MACH_MSG_TYPE_MAKE_SEND		20	/* Must hold receive rights */
#define MACH_MSG_TYPE_MAKE_SEND_ONCE	21	/* Must hold receive rights */
```

— S5, `include/mach/message.h`
<https://cgit.git.savannah.gnu.org/cgit/hurd/gnumach.git/plain/include/mach/message.h>

```c
#define MACH_MSG_TYPE_MOVE_RECEIVE      16      /* Must hold receive right */
#define MACH_MSG_TYPE_MOVE_SEND         17      /* Must hold send right(s) */
#define MACH_MSG_TYPE_MOVE_SEND_ONCE    18      /* Must hold sendonce right */
#define MACH_MSG_TYPE_COPY_SEND         19      /* Must hold send right(s) */
#define MACH_MSG_TYPE_MAKE_SEND         20      /* Must hold receive right */
#define MACH_MSG_TYPE_MAKE_SEND_ONCE    21      /* Must hold receive right */
```

— S7, `osfmk/mach/message.h`
<https://cdn.jsdelivr.net/gh/apple-oss-distributions/xnu@main/osfmk/mach/message.h>

*Claim:* the disposition is normally carried in the message-header bits (`MACH_MSGH_BITS_REMOTE` /
`MACH_MSGH_BITS_LOCAL`) or in a port descriptor's `disposition` field.

> The value of MACH_MSGH_BITS_REMOTE determines the interpretation of the msgh_remote_port field.
> It is handled like a msgt_name.

— S5, `include/mach/message.h`
<https://cgit.git.savannah.gnu.org/cgit/hurd/gnumach.git/plain/include/mach/message.h>

> The value of MACH_MSGH_BITS_REMOTE determines the interpretation
> of the msgh_remote_port field.  It is handled like a msgt_name,
> but must result in a send or send-once type right.
>
> The value of MACH_MSGH_BITS_LOCAL determines the interpretation
> of the msgh_local_port field.  It is handled like a msgt_name,
> and also must result in a send or send-once type right.

— S7, `osfmk/mach/message.h`
<https://cdn.jsdelivr.net/gh/apple-oss-distributions/xnu@main/osfmk/mach/message.h>

### 4.2 `mach_port_insert_right` — insert one of the caller's rights into a task, by disposition

> The mach_port_insert_right function inserts into task the caller's right for a port, using a
> specified name for the right in the target task.
>
> The specified name can't be one of the reserved values MACH_PORT_NULL or MACH_PORT_DEAD. The
> right can't be MACH_PORT_NULL or MACH_PORT_DEAD.
>
> The argument right_type specifies a right to be inserted and how that right should be extracted
> from the caller. It should be a value appropriate for msgt_name; see mach_msg.
>
> If right_type is MACH_MSG_TYPE_MAKE_SEND, MACH_MSG_TYPE_MOVE_SEND, or MACH_MSG_TYPE_COPY_SEND,
> then a send right is inserted. If the target already holds send or receive rights for the port,
> then name should denote those rights in the target. Otherwise, name should be unused in the
> target. If the target already has send rights, then those send rights gain an additional user
> reference. Otherwise, the target gains a send right, with a user reference count of one.
>
> If right_type is MACH_MSG_TYPE_MAKE_SEND_ONCE or MACH_MSG_TYPE_MOVE_SEND_ONCE, then a send-once
> right is inserted. The name should be unused in the target. The target gains a send-once right.
>
> If right_type is MACH_MSG_TYPE_MOVE_RECEIVE, then a receive right is inserted. If the target
> already holds send rights for the port, then name should denote those rights in the target.
> Otherwise, name should be unused in the target. The receive right is moved into the target task.

— S2, `mach_port_insert_right` (pp. 49–50)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

Same text, verbatim, in the GNU Mach manual:

> The argument right_type specifies a right to be inserted and how that right should be extracted
> from the caller. It should be a value appropriate for msgt_name; see `mach_msg`.

— S3f, §4.3.5 Ports and other Tasks
<https://www.gnu.org/software/hurd/gnumach-doc/Ports-and-other-Tasks.html>

### 4.3 `mach_port_extract_right` — pull a right out of a task *as if it had sent it*

> The mach_port_extract_right function extracts a port right from the target task and returns it to
> the caller as if the task sent the right voluntarily, using desired_type as the value of
> msgt_name. See mach_msg.
>
> The returned value of acquired_type will be MACH_MSG_TYPE_PORT_SEND if a send right is extracted,
> MACH_MSG_TYPE_PORT_RECEIVE if a receive right is extracted, and MACH_MSG_TYPE_PORT_SEND_ONCE if a
> send-once right is extracted.

— S2, `mach_port_extract_right` (p. 42)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

> The function mach_port_extract_right extracts a port right from the target task and returns it to
> the caller as if the task sent the right voluntarily, using desired_type as the value of
> msgt_name.

— S3f, §4.3.5 Ports and other Tasks
<https://www.gnu.org/software/hurd/gnumach-doc/Ports-and-other-Tasks.html>

*Claim:* the two calls are the doc's stated equivalents of "the target sending the right in a
message" / "the target receiving the right in a message":

> Rights can also be forcefully copied or moved by port_name_space [port_name]mach_port_extract_right
> (the equivalent of the target sending the right in a message) and port_name_space
> [port_name]mach_port_insert_right (the equivalent of the target receiving the right in a message).

— S1, Chapter 3, §Port Rights (p. 31)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

### 4.4 `mach_port_mod_refs` — signed delta on one named right kind

> The mach_port_mod_refs function requests that the number of user references a task has for a
> right be changed. This results in the right being destroyed, if the number of user references is
> changed to zero.
>
> The name should denote the specified right. The number of user references for the right is changed
> by the amount delta, subject to the following restrictions: port sets, receive rights, and
> send-once rights may only have one user reference. The resulting number of user references can't
> be negative. If the resulting number of user references is zero, the effect is to de-allocate the
> right. For dead names and send rights, there is an implementation-defined maximum number of user
> references.
>
> If the call destroys the right, then the effect is as described for mach_port_destroy, with the
> exception that mach_port_destroy simultaneously destroys all the rights denoted by a name, while
> mach_port_mod_refs can only destroy one right. The name will be available for reuse if it only
> denoted the one right.

— S2, `mach_port_mod_refs` (pp. 51–52)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

> right
> [in scalar] The type of right / entity being modified: MACH_PORT_RIGHT_SEND,
> MACH_PORT_RIGHT_RECEIVE, MACH_PORT_RIGHT_SEND_ONCE, MACH_PORT_RIGHT_PORT_SET or
> MACH_PORT_RIGHT_DEAD_NAME.
> delta
> [in scalar] Signed change to the number of user references.

— S2, `mach_port_mod_refs` (p. 52)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

### 4.5 `mach_port_deallocate` — fail-safe "-1" of a send / send-once / dead-name reference

> The mach_port_deallocate function releases a user reference for a right. It is an alternate form
> of mach_port_mod_refs that allows a task to release a user reference for a send or send-once
> right without failing if the port has died and the right is now actually a dead name.
>
> If name denotes a dead name, send right, or send-once right, then the right loses one user
> reference. If it only had one user reference, then the right is destroyed.

— S2, `mach_port_deallocate` (p. 39)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

> port_name_space [port_name]mach_port_deallocate is similar to mach_port_mod_refs, but it always
> decrements the count by 1, and it will only decrement the send (or send-once) reference count.
> This routine is useful for manipulating the reference count for a port name that may have become
> dead since the decision was made to modify the name.

— S1, Chapter 3, §Port Name Space (p. 34)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

### 4.6 Destroying a send-once right *is* a transfer of authority (to the port owner)

*Claim:* deallocating a send-once right does not merely drop it; the kernel turns it into a
send-once notification, so the guarantee survives.

> If name denotes a send-once right, then the send-once right is used to produce a send-once
> notification for the port.

— S2, `mach_port_destroy` (p. 41)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

> If the name is made available for reuse, perhaps because of mach_port_destroy or
> mach_port_mod_refs, or the name denotes a send-once right which has a message sent to it, then the
> registered send-once right is used to generate a port-deleted notification instead.

— S2, `mach_port_request_notification` (p. 60)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

---

## 5. "Make send right" vs "copy send right"

This is the closest Mach has to a **derive** vs **duplicate** pair, and the distinction is stated in
three load-bearing places.

**(a) Different precondition on the caller's right:**

> MACH_MSG_TYPE_MAKE_SEND
> The message will carry a send right, but the caller must supply a receive right. The send right is
> created from the receive right, and the receive right's make-send count is incremented.
> MACH_MSG_TYPE_COPY_SEND
> The message will carry a send right, and the caller should supply a send right. The user
> reference count for the supplied send right is not changed.

— S2, §Port Rights (p. 10)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

The header comments say it in one line each:

```c
#define MACH_MSG_TYPE_COPY_SEND		19	/* Must hold send rights */
#define MACH_MSG_TYPE_MAKE_SEND		20	/* Must hold receive rights */
```

— S5, `include/mach/message.h`
<https://cgit.git.savannah.gnu.org/cgit/hurd/gnumach.git/plain/include/mach/message.h>

```c
#define MACH_MSG_TYPE_COPY_SEND         19      /* Must hold send right(s) */
#define MACH_MSG_TYPE_MAKE_SEND         20      /* Must hold receive right */
```

— S7, `osfmk/mach/message.h`
<https://cdn.jsdelivr.net/gh/apple-oss-distributions/xnu@main/osfmk/mach/message.h>

**(b) Only the derive is accounted and observable:** the receive right carries a *make-send count*
that is incremented only by `MACH_MSG_TYPE_MAKE_SEND`, and that counter is what drives no-senders
notifications.

> Port names that name receive rights have an associated make-send count, used for no-more-sender
> notification processing. The make-send count is the kernel's count of the number of times a send
> right was made from the receive right (with a message element that is a port right specifying the
> MACH_MSG_TYPE_MAKE_SEND type descriptor for mach_msg). This make-send count is set to zero when a
> port is created, and reset to zero whenever the receive right is transmitted in a message. It can
> also be changed with port_name_space [port_name]mach_port_set_mscount. The make-send count is
> included in the no-more-senders notification message.

— S1, Chapter 3, §Port Name Space (p. 34)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_principles.ps>

> The no-senders notification carries the value the port's make-send count had when it was
> generated. The make-send count is incremented whenever MACH_MSG_TYPE_MAKE_SEND is used to create a
> new send right from the receive right. The make-send count is reset to zero when the receive right
> is carried in a message.

— S2, `mach_port_request_notification` (p. 60)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

**(c) Copying only counts references; it does not create a new derivation and does not touch the
make-send count.** The manual's other copy/move calls (`mach_port_insert_right`,
`mach_port_extract_right`) reuse the same dispositions, so `MAKE_SEND` vs `COPY_SEND` is the
*only* derive/duplicate axis in the interface:

> If right_type is MACH_MSG_TYPE_MAKE_SEND, MACH_MSG_TYPE_MOVE_SEND, or MACH_MSG_TYPE_COPY_SEND,
> then a send right is inserted. If the target already holds send or receive rights for the port,
> then name should denote those rights in the target. Otherwise, name should be unused in the
> target. If the target already has send rights, then those send rights gain an additional user
> reference. Otherwise, the target gains a send right, with a user reference count of one.

— S2, `mach_port_insert_right` (p. 50)
<https://www.cs.cmu.edu/afs/cs/project/mach/public/doc/osf/kernel_interface.Z>

**Summary of the distinction in the sources' own terms:**

| | `MACH_MSG_TYPE_MAKE_SEND` | `MACH_MSG_TYPE_COPY_SEND` |
|---|---|---|
| Caller must hold | receive right (S5/S7 comment; S2 p. 10) | send right (S5/S7 comment; S2 p. 10) |
| Effect on receive right | "created from the receive right, and the receive right's make-send count is incremented" (S2 p. 10) | not applicable to the receive right; "The user reference count for the supplied send right is not changed" (S2 p. 10) |
| Accounting / observability | make-send count, reported in no-senders notifications (S1 p. 34; S2 p. 60) | user-reference count only (S2 p. 10; S2 pp. 51–52) |
| Can be done for a send-once right? | No — only `MAKE_SEND_ONCE`, and it too requires the receive right; "send once rights can only be created from the receive right" (S2 p. 10) | No `COPY_SEND_ONCE` exists; the six dispositions are the complete set (S5/S7) |

---

## 6. NOT FOUND

- **NOT FOUND:** the phrases "one-shot", "one-shot authorization", "oat" or any design-rationale
  sentence about send-once rights beyond the guarantee wording (§2.5).
- **NOT FOUND:** any primary-source sentence asserting port rights are "not a bitmask of orthogonal
  permissions"; the bitmask/kind separation is established only by the definitions and header
  comments quoted in §3.
- **NOT FOUND:** a `MACH_MSG_TYPE_COPY_SEND_ONCE` disposition — it does not exist in S5, S7, S2 or
  S3c; send-once rights may only be created (`MAKE_SEND_ONCE`) or moved (`MOVE_SEND_ONCE`).
- **NOT FOUND:** in S1/S2, a description of `mach_port_insert_right`/`mach_port_extract_right` in
  which a right type other than send / send-once / receive may be inserted or extracted (port-set
  rights and dead names are name-space entries, not transferable rights).
- **NOT AVAILABLE:** the exact bytes of Apple XNU `osfmk/mach/port.h` could not be fetched from
  `github.com` during this session (HTTP 503) or `raw.githubusercontent.com` (DNS blocked); the
  quotes in §1.6 and §3 come from the jsDelivr mirror of `apple-oss-distributions/xnu@main` (S6),
  which is the same file content. The canonical repository path is
  <https://github.com/apple-oss-distributions/xnu/blob/main/osfmk/mach/port.h>.
