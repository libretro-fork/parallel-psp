# aemu_postoffice client

The client half of https://github.com/Kethen/aemu_postoffice (branch `ppsspp`,
commit 9e53363), written anew for the core. GPLv3, see LICENSE.txt.

It speaks the same protocol. What differs:

- One thread, the emulation's, calls all of it, and nothing in it waits: not for
  a connection, nor for the relay's greeting, nor for room to send. So there are
  no threads, no atomics and nothing to cancel.
- What the host doesn't take at once goes out with a later call, or once a frame.
- What came before the other end closed can still be read.
- It is C89, and has IPv4 only, as the core does.
