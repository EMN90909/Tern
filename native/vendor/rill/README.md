# Rill asynchronous gateway candidate

Build native/build.sh and run build/native/tern-native-rill with the same arguments as the legacy listener. Rill's native readiness host is vendored verbatim from EMN90909/Rill commit 5ed8a5c6f1c229405671e6dae6f21c0477d4c553 under Apache-2.0. The gateway uses one external libmicrohttpd event loop, Rill OS readiness, libcurl multi for concurrent upstream I/O with a shared connection cache, bounded requests and a 32-transfer limit, ISR coalescing, generation fencing and nonblocking shell/tail streaming. The existing legacy listener remains available until qualification.

This is a native Rill-host integration, not execution of Rill's Noqeri TaskSlot scheduler. The readiness host uses select and has an FD_SETSIZE ceiling. It is not a substitute for large-connection epoll/kqueue load testing. All routes remain public-only with the same origin and cache policy checks. Run the native-rendering and cancellation/load tests before deployment.
