;; Copyright (C) 2026 Intel Corporation. All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
;;
;; One wrapper for each socket call of libc-wasi. The host test writes the
;; arguments in the memory, and reads there what the call gives. fd_close is
;; here because it is what closes a socket, fd_write and fd_pwrite because
;; they write on one.
(module
  (import "wasi_snapshot_preview1" "sock_accept"
    (func $sock_accept (param i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_addr_local"
    (func $sock_addr_local (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_addr_remote"
    (func $sock_addr_remote (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_addr_resolve"
    (func $sock_addr_resolve (param i32 i32 i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_bind"
    (func $sock_bind (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_close"
    (func $sock_close (param i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_connect"
    (func $sock_connect (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_broadcast"
    (func $sock_get_broadcast (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_keep_alive"
    (func $sock_get_keep_alive (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_linger"
    (func $sock_get_linger (param i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_recv_buf_size"
    (func $sock_get_recv_buf_size (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_recv_timeout"
    (func $sock_get_recv_timeout (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_reuse_addr"
    (func $sock_get_reuse_addr (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_reuse_port"
    (func $sock_get_reuse_port (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_send_buf_size"
    (func $sock_get_send_buf_size (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_send_timeout"
    (func $sock_get_send_timeout (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_tcp_fastopen_connect"
    (func $sock_get_tcp_fastopen_connect (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_tcp_keep_idle"
    (func $sock_get_tcp_keep_idle (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_tcp_keep_intvl"
    (func $sock_get_tcp_keep_intvl (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_tcp_no_delay"
    (func $sock_get_tcp_no_delay (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_tcp_quick_ack"
    (func $sock_get_tcp_quick_ack (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_ip_multicast_loop"
    (func $sock_get_ip_multicast_loop (param i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_ip_multicast_ttl"
    (func $sock_get_ip_multicast_ttl (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_ip_ttl"
    (func $sock_get_ip_ttl (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_get_ipv6_only"
    (func $sock_get_ipv6_only (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_listen"
    (func $sock_listen (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_open"
    (func $sock_open (param i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_recv"
    (func $sock_recv (param i32 i32 i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_recv_from"
    (func $sock_recv_from (param i32 i32 i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_send"
    (func $sock_send (param i32 i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_send_to"
    (func $sock_send_to (param i32 i32 i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_broadcast"
    (func $sock_set_broadcast (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_keep_alive"
    (func $sock_set_keep_alive (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_linger"
    (func $sock_set_linger (param i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_recv_buf_size"
    (func $sock_set_recv_buf_size (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_recv_timeout"
    (func $sock_set_recv_timeout (param i32 i64) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_reuse_addr"
    (func $sock_set_reuse_addr (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_reuse_port"
    (func $sock_set_reuse_port (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_send_buf_size"
    (func $sock_set_send_buf_size (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_send_timeout"
    (func $sock_set_send_timeout (param i32 i64) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_tcp_fastopen_connect"
    (func $sock_set_tcp_fastopen_connect (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_tcp_keep_idle"
    (func $sock_set_tcp_keep_idle (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_tcp_keep_intvl"
    (func $sock_set_tcp_keep_intvl (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_tcp_no_delay"
    (func $sock_set_tcp_no_delay (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_tcp_quick_ack"
    (func $sock_set_tcp_quick_ack (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_ip_multicast_loop"
    (func $sock_set_ip_multicast_loop (param i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_ip_multicast_ttl"
    (func $sock_set_ip_multicast_ttl (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_ip_add_membership"
    (func $sock_set_ip_add_membership (param i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_ip_drop_membership"
    (func $sock_set_ip_drop_membership (param i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_ip_ttl"
    (func $sock_set_ip_ttl (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_set_ipv6_only"
    (func $sock_set_ipv6_only (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_shutdown"
    (func $sock_shutdown (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_close"
    (func $fd_close (param i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_write"
    (func $fd_write (param i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_pwrite"
    (func $fd_pwrite (param i32 i32 i32 i64 i32) (result i32)))

  (memory (export "memory") 1 1)

  ;; What makes this a WASI reactor
  (func (export "_initialize"))

  (func (export "sock_accept") (param i32 i32 i32) (result i32)
    (call $sock_accept
      (local.get 0) (local.get 1) (local.get 2)))
  (func (export "sock_addr_local") (param i32 i32) (result i32)
    (call $sock_addr_local
      (local.get 0) (local.get 1)))
  (func (export "sock_addr_remote") (param i32 i32) (result i32)
    (call $sock_addr_remote
      (local.get 0) (local.get 1)))
  (func (export "sock_addr_resolve") (param i32 i32 i32 i32 i32 i32) (result i32)
    (call $sock_addr_resolve
      (local.get 0) (local.get 1) (local.get 2)
      (local.get 3) (local.get 4) (local.get 5)))
  (func (export "sock_bind") (param i32 i32) (result i32)
    (call $sock_bind
      (local.get 0) (local.get 1)))
  (func (export "sock_close") (param i32) (result i32)
    (call $sock_close
      (local.get 0)))
  (func (export "sock_connect") (param i32 i32) (result i32)
    (call $sock_connect
      (local.get 0) (local.get 1)))
  (func (export "sock_get_broadcast") (param i32 i32) (result i32)
    (call $sock_get_broadcast
      (local.get 0) (local.get 1)))
  (func (export "sock_get_keep_alive") (param i32 i32) (result i32)
    (call $sock_get_keep_alive
      (local.get 0) (local.get 1)))
  (func (export "sock_get_linger") (param i32 i32 i32) (result i32)
    (call $sock_get_linger
      (local.get 0) (local.get 1) (local.get 2)))
  (func (export "sock_get_recv_buf_size") (param i32 i32) (result i32)
    (call $sock_get_recv_buf_size
      (local.get 0) (local.get 1)))
  (func (export "sock_get_recv_timeout") (param i32 i32) (result i32)
    (call $sock_get_recv_timeout
      (local.get 0) (local.get 1)))
  (func (export "sock_get_reuse_addr") (param i32 i32) (result i32)
    (call $sock_get_reuse_addr
      (local.get 0) (local.get 1)))
  (func (export "sock_get_reuse_port") (param i32 i32) (result i32)
    (call $sock_get_reuse_port
      (local.get 0) (local.get 1)))
  (func (export "sock_get_send_buf_size") (param i32 i32) (result i32)
    (call $sock_get_send_buf_size
      (local.get 0) (local.get 1)))
  (func (export "sock_get_send_timeout") (param i32 i32) (result i32)
    (call $sock_get_send_timeout
      (local.get 0) (local.get 1)))
  (func (export "sock_get_tcp_fastopen_connect") (param i32 i32) (result i32)
    (call $sock_get_tcp_fastopen_connect
      (local.get 0) (local.get 1)))
  (func (export "sock_get_tcp_keep_idle") (param i32 i32) (result i32)
    (call $sock_get_tcp_keep_idle
      (local.get 0) (local.get 1)))
  (func (export "sock_get_tcp_keep_intvl") (param i32 i32) (result i32)
    (call $sock_get_tcp_keep_intvl
      (local.get 0) (local.get 1)))
  (func (export "sock_get_tcp_no_delay") (param i32 i32) (result i32)
    (call $sock_get_tcp_no_delay
      (local.get 0) (local.get 1)))
  (func (export "sock_get_tcp_quick_ack") (param i32 i32) (result i32)
    (call $sock_get_tcp_quick_ack
      (local.get 0) (local.get 1)))
  (func (export "sock_get_ip_multicast_loop") (param i32 i32 i32) (result i32)
    (call $sock_get_ip_multicast_loop
      (local.get 0) (local.get 1) (local.get 2)))
  (func (export "sock_get_ip_multicast_ttl") (param i32 i32) (result i32)
    (call $sock_get_ip_multicast_ttl
      (local.get 0) (local.get 1)))
  (func (export "sock_get_ip_ttl") (param i32 i32) (result i32)
    (call $sock_get_ip_ttl
      (local.get 0) (local.get 1)))
  (func (export "sock_get_ipv6_only") (param i32 i32) (result i32)
    (call $sock_get_ipv6_only
      (local.get 0) (local.get 1)))
  (func (export "sock_listen") (param i32 i32) (result i32)
    (call $sock_listen
      (local.get 0) (local.get 1)))
  (func (export "sock_open") (param i32 i32 i32 i32) (result i32)
    (call $sock_open
      (local.get 0) (local.get 1) (local.get 2)
      (local.get 3)))
  (func (export "sock_recv") (param i32 i32 i32 i32 i32 i32) (result i32)
    (call $sock_recv
      (local.get 0) (local.get 1) (local.get 2)
      (local.get 3) (local.get 4) (local.get 5)))
  (func (export "sock_recv_from") (param i32 i32 i32 i32 i32 i32) (result i32)
    (call $sock_recv_from
      (local.get 0) (local.get 1) (local.get 2)
      (local.get 3) (local.get 4) (local.get 5)))
  (func (export "sock_send") (param i32 i32 i32 i32 i32) (result i32)
    (call $sock_send
      (local.get 0) (local.get 1) (local.get 2)
      (local.get 3) (local.get 4)))
  (func (export "sock_send_to") (param i32 i32 i32 i32 i32 i32) (result i32)
    (call $sock_send_to
      (local.get 0) (local.get 1) (local.get 2)
      (local.get 3) (local.get 4) (local.get 5)))
  (func (export "sock_set_broadcast") (param i32 i32) (result i32)
    (call $sock_set_broadcast
      (local.get 0) (local.get 1)))
  (func (export "sock_set_keep_alive") (param i32 i32) (result i32)
    (call $sock_set_keep_alive
      (local.get 0) (local.get 1)))
  (func (export "sock_set_linger") (param i32 i32 i32) (result i32)
    (call $sock_set_linger
      (local.get 0) (local.get 1) (local.get 2)))
  (func (export "sock_set_recv_buf_size") (param i32 i32) (result i32)
    (call $sock_set_recv_buf_size
      (local.get 0) (local.get 1)))
  (func (export "sock_set_recv_timeout") (param i32 i64) (result i32)
    (call $sock_set_recv_timeout
      (local.get 0) (local.get 1)))
  (func (export "sock_set_reuse_addr") (param i32 i32) (result i32)
    (call $sock_set_reuse_addr
      (local.get 0) (local.get 1)))
  (func (export "sock_set_reuse_port") (param i32 i32) (result i32)
    (call $sock_set_reuse_port
      (local.get 0) (local.get 1)))
  (func (export "sock_set_send_buf_size") (param i32 i32) (result i32)
    (call $sock_set_send_buf_size
      (local.get 0) (local.get 1)))
  (func (export "sock_set_send_timeout") (param i32 i64) (result i32)
    (call $sock_set_send_timeout
      (local.get 0) (local.get 1)))
  (func (export "sock_set_tcp_fastopen_connect") (param i32 i32) (result i32)
    (call $sock_set_tcp_fastopen_connect
      (local.get 0) (local.get 1)))
  (func (export "sock_set_tcp_keep_idle") (param i32 i32) (result i32)
    (call $sock_set_tcp_keep_idle
      (local.get 0) (local.get 1)))
  (func (export "sock_set_tcp_keep_intvl") (param i32 i32) (result i32)
    (call $sock_set_tcp_keep_intvl
      (local.get 0) (local.get 1)))
  (func (export "sock_set_tcp_no_delay") (param i32 i32) (result i32)
    (call $sock_set_tcp_no_delay
      (local.get 0) (local.get 1)))
  (func (export "sock_set_tcp_quick_ack") (param i32 i32) (result i32)
    (call $sock_set_tcp_quick_ack
      (local.get 0) (local.get 1)))
  (func (export "sock_set_ip_multicast_loop") (param i32 i32 i32) (result i32)
    (call $sock_set_ip_multicast_loop
      (local.get 0) (local.get 1) (local.get 2)))
  (func (export "sock_set_ip_multicast_ttl") (param i32 i32) (result i32)
    (call $sock_set_ip_multicast_ttl
      (local.get 0) (local.get 1)))
  (func (export "sock_set_ip_add_membership") (param i32 i32 i32) (result i32)
    (call $sock_set_ip_add_membership
      (local.get 0) (local.get 1) (local.get 2)))
  (func (export "sock_set_ip_drop_membership") (param i32 i32 i32) (result i32)
    (call $sock_set_ip_drop_membership
      (local.get 0) (local.get 1) (local.get 2)))
  (func (export "sock_set_ip_ttl") (param i32 i32) (result i32)
    (call $sock_set_ip_ttl
      (local.get 0) (local.get 1)))
  (func (export "sock_set_ipv6_only") (param i32 i32) (result i32)
    (call $sock_set_ipv6_only
      (local.get 0) (local.get 1)))
  (func (export "sock_shutdown") (param i32 i32) (result i32)
    (call $sock_shutdown
      (local.get 0) (local.get 1)))
  (func (export "fd_close") (param i32) (result i32)
    (call $fd_close
      (local.get 0)))
  (func (export "fd_write") (param i32 i32 i32 i32) (result i32)
    (call $fd_write
      (local.get 0) (local.get 1) (local.get 2) (local.get 3)))
  (func (export "fd_pwrite") (param i32 i32 i32 i64 i32) (result i32)
    (call $fd_pwrite
      (local.get 0) (local.get 1) (local.get 2)
      (local.get 3) (local.get 4)))
)
