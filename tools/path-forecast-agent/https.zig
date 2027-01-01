//! aether_https_get(): one HTTPS GET, for an image with no CA files.
//!
//! TLS is std.crypto.tls.Client, TLS 1.3 only, trusting only roots.pem. Each
//! request runs in a forked child: killing it is what makes the time limit
//! cover the DNS lookup too, its memory goes back at once, and a fault while
//! reading hostile bytes cannot take the program down with it.
//!
//! Zig 0.17.0's client checks names, dates and signatures of the chain, but not
//! whether an issuer may issue at all, so the owner of any certificate under
//! these roots could sign one for NOAA's name. checkChain() closes that.
const std = @import("std");
const builtin = @import("builtin");
const linux = std.os.linux;
const tls = std.crypto.tls;
const Certificate = std.crypto.Certificate;
const der = Certificate.der;
const page = std.heap.page_allocator;

/// Ends the child, and so the request, not the program.
pub const panic = std.debug.FullPanic(struct {
    fn stop(message: []const u8, address: ?usize) noreturn {
        _ = address;
        _ = c.write(2, message.ptr, message.len);
        _ = c.write(2, "\n", 1);
        @trap();
    }
}.stop);

const shipped_roots = @embedFile("roots.pem");

// The same numbers are in solar.h.
const Code = enum(c_int) {
    internal = -1,
    bad_url = -2,
    dns = -3,
    connect = -4,
    timeout = -5,
    cert_dates = -6,
    cert_host = -7,
    cert_untrusted = -8,
    tls = -9,
    http = -10,
    too_large = -11,
    redirect = -12,
    roots_expired = -13,
};

const Error = error{
    Internal,
    BadUrl,
    Dns,
    Connect,
    CertDates,
    CertHost,
    CertUntrusted,
    Tls,
    Http,
    TooLarge,
    Redirect,
    RootsExpired,
};

fn codeOf(err: Error) c_int {
    return @backingInt(@as(Code, switch (err) {
        error.Internal => .internal,
        error.BadUrl => .bad_url,
        error.Dns => .dns,
        error.Connect => .connect,
        error.CertDates => .cert_dates,
        error.CertHost => .cert_host,
        error.CertUntrusted => .cert_untrusted,
        error.Tls => .tls,
        error.Http => .http,
        error.TooLarge => .too_large,
        error.Redirect => .redirect,
        error.RootsExpired => .roots_expired,
    }));
}

const c = struct {
    extern "c" fn fork() c_int;
    extern "c" fn _exit(code: c_int) noreturn;
    extern "c" fn pipe2(fds: *[2]c_int, flags: c_int) c_int;
    extern "c" fn dup2(old: c_int, new: c_int) c_int;
    extern "c" fn close(fd: c_int) c_int;
    extern "c" fn read(fd: c_int, buf: [*]u8, len: usize) isize;
    extern "c" fn write(fd: c_int, buf: [*]const u8, len: usize) isize;
    extern "c" fn send(fd: c_int, buf: [*]const u8, len: usize, flags: c_int) isize;
    extern "c" fn socket(domain: c_int, kind: c_int, protocol: c_int) c_int;
    extern "c" fn connect(fd: c_int, addr: *const anyopaque, len: u32) c_int;
    extern "c" fn setsockopt(fd: c_int, level: c_int, name: c_int, value: *const anyopaque, len: u32) c_int;
    extern "c" fn poll(fds: *linux.pollfd, count: c_ulong, timeout: c_int) c_int;
    extern "c" fn kill(pid: c_int, sig: c_int) c_int;
    extern "c" fn waitpid(pid: c_int, status: ?*c_int, options: c_int) c_int;
    extern "c" fn getaddrinfo(host: [*:0]const u8, port: [*:0]const u8, hints: *const linux.addrinfo, found: *?*linux.addrinfo) c_int;
};

const max_head = 16 * 1024;
const max_handshake = 64 * 1024;
const connect_seconds = 4;
const tries_per_family = 2;

/// Returns the length of the body, or a negative Code. Blocks for timeout_ms at
/// most. Safe in a program with threads; the calling thread needs a 512 KB
/// stack.
export fn aether_https_get(url: [*:0]const u8, out: [*]u8, cap: usize, timeout_ms: c_int) c_int {
    return request(std.mem.span(url), shipped_roots, 0, out[0..cap], timeout_ms);
}

fn nowMs() i64 {
    var t: linux.timespec = undefined;
    _ = linux.clock_gettime(.MONOTONIC, &t);
    return @as(i64, t.sec) * 1000 + @divTrunc(@as(i64, t.nsec), 1_000_000);
}

fn wallSeconds() i64 {
    var t: linux.timespec = undefined;
    _ = linux.clock_gettime(.REALTIME, &t);
    return t.sec;
}

fn interrupted(rc: isize) bool {
    return rc < 0 and std.c._errno().* == @backingInt(linux.E.INTR);
}

/// `now` is 0 for the system clock.
fn request(url: []const u8, roots: []const u8, now: i64, out: []u8, timeout_ms: c_int) c_int {
    const deadline = nowMs() + @max(timeout_ms, 0);
    const internal = @backingInt(Code.internal);
    if (out.len > std.math.maxInt(c_int)) return internal;
    var fds: [2]c_int = undefined;
    const cloexec = 0o2000000;
    if (c.pipe2(&fds, cloexec) != 0) return internal;
    const pid = c.fork();
    if (pid == 0) child(fds[1], url, roots, if (now == 0) wallSeconds() else now, out.len);
    _ = c.close(fds[1]);
    defer _ = c.close(fds[0]);
    if (pid < 0) return internal;
    defer {
        _ = c.kill(pid, 9);
        while (interrupted(c.waitpid(pid, null, 0))) {}
    }

    // The child sends its code, then the body.
    var code_bytes: [4]u8 = undefined;
    var got: usize = 0;
    while (true) {
        const left = deadline - nowMs();
        if (left <= 0) return @backingInt(Code.timeout);
        var pfd: linux.pollfd = .{ .fd = fds[0], .events = linux.POLL.IN, .revents = 0 };
        const ready = c.poll(&pfd, 1, @intCast(@min(left, std.math.maxInt(c_int))));
        if (ready == 0 or interrupted(ready)) continue;
        if (ready < 0) return internal;
        const dest = if (got < 4) code_bytes[got..] else out[got - 4 ..];
        if (dest.len == 0) break;
        const n = c.read(fds[0], dest.ptr, dest.len);
        if (interrupted(n)) continue;
        if (n < 0) return internal;
        if (n == 0) break;
        got += @intCast(n);
    }
    if (got < 4) return internal;
    const code = std.mem.readInt(i32, &code_bytes, .native);
    if (code >= 0 and got - 4 != @as(usize, @intCast(code))) return internal;
    return code;
}

fn child(pipe: c_int, url: []const u8, roots: []const u8, now: i64, cap: usize) noreturn {
    // None of the program's sockets and files stay open in here.
    if (c.dup2(pipe, 3) != 3) c._exit(1);
    if (linux.errno(linux.syscall3(.close_range, 4, std.math.maxInt(u32), 0)) != .SUCCESS) {
        var fd: c_int = 4;
        while (fd < 1024) : (fd += 1) _ = c.close(fd);
    }
    var body: []const u8 = "";
    const code: i32 = if (fetch(url, roots, now, cap)) |found| code: {
        body = found;
        break :code @intCast(found.len);
    } else |err| codeOf(err);
    writeAll(std.mem.asBytes(&code));
    writeAll(body);
    c._exit(0);
}

fn writeAll(bytes: []const u8) void {
    var done: usize = 0;
    while (done < bytes.len) {
        const n = c.write(3, bytes[done..].ptr, bytes.len - done);
        if (interrupted(n)) continue;
        if (n <= 0) c._exit(1);
        done += @intCast(n);
    }
}

// -- Everything below runs in the child, which never frees memory. ------------

const Url = struct {
    host: [:0]const u8,
    port: [:0]const u8,
    path: []const u8,

    fn parse(text: []const u8) Error!Url {
        const scheme = "https://";
        if (!std.mem.startsWith(u8, text, scheme) or text.len > 1024) return error.BadUrl;
        const rest = text[scheme.len..];
        const slash = std.mem.findScalar(u8, rest, '/') orelse rest.len;
        const authority = rest[0..slash];
        const colon = std.mem.findScalar(u8, authority, ':');
        const host = authority[0 .. colon orelse authority.len];
        const port = if (colon) |at| authority[at + 1 ..] else "443";
        if (host.len == 0 or host.len > 253) return error.BadUrl;
        for (host) |ch| if (!std.ascii.isAlphanumeric(ch) and ch != '.' and ch != '-') return error.BadUrl;
        if (port.len == 0 or port.len > 5) return error.BadUrl;
        for (port) |ch| if (!std.ascii.isDigit(ch)) return error.BadUrl;
        return .{
            .host = page.dupeSentinel(u8, host, 0) catch return error.Internal,
            .port = page.dupeSentinel(u8, port, 0) catch return error.Internal,
            .path = try checkedPath(if (slash == rest.len) "/" else rest[slash..]),
        };
    }

    fn checkedPath(path: []const u8) Error![]const u8 {
        for (path) |ch| if (ch <= ' ' or ch >= 0x7f) return error.BadUrl;
        return path;
    }

    /// Where a redirect leads: the same host and port over HTTPS, or an error.
    fn redirected(from: Url, location: []const u8) Error!Url {
        if (std.mem.startsWith(u8, location, "/") and !std.mem.startsWith(u8, location, "//")) {
            return .{ .host = from.host, .port = from.port, .path = checkedPath(location) catch return error.Redirect };
        }
        const to = parse(location) catch return error.Redirect;
        if (!std.ascii.eqlIgnoreCase(to.host, from.host) or !std.mem.eql(u8, to.port, from.port)) return error.Redirect;
        return to;
    }
};

fn fetch(text: []const u8, pem: []const u8, now: i64, cap: usize) Error![]const u8 {
    var roots = try loadRoots(pem, now);
    if (roots.map.count() == 0) return error.RootsExpired;
    const url: Url = try .parse(text);
    switch (try get(url, &roots, now, cap)) {
        .body => |body| return body,
        .location => |location| switch (try get(try url.redirected(location), &roots, now, cap)) {
            .body => |body| return body,
            .location => return error.Redirect,
        },
    }
}

/// Text between the certificates is a comment. Expired roots are left out.
fn loadRoots(pem: []const u8, now: i64) Error!Certificate.Bundle {
    const begin = "-----BEGIN CERTIFICATE-----";
    const end = "-----END CERTIFICATE-----";
    const base64 = std.base64.standard.decoderWithIgnore(" \t\r\n");
    var roots: Certificate.Bundle = .empty;
    roots.bytes.ensureUnusedCapacity(page, pem.len) catch return error.Internal;
    var rest = pem;
    while (std.mem.find(u8, rest, begin)) |at| {
        const encoded = rest[at + begin.len ..];
        const len = std.mem.find(u8, encoded, end) orelse return error.Internal;
        const start = roots.bytes.items.len;
        roots.bytes.items.len += base64.decode(roots.bytes.unusedCapacitySlice(), encoded[0..len]) catch return error.Internal;
        roots.parseCert(page, @intCast(start), now) catch return error.Internal;
        rest = encoded[len..];
    }
    return roots;
}

fn dial(url: Url) Error!c_int {
    var hints = std.mem.zeroes(linux.addrinfo);
    hints.socktype = linux.SOCK.STREAM;
    var first: ?*linux.addrinfo = null;
    // musl reads /etc/resolv.conf, and asks 127.0.0.1 when there is none.
    if (c.getaddrinfo(url.host, url.port, &hints, &first) != 0) return error.Dns;
    for ([_]i32{ linux.AF.INET, linux.AF.INET6 }) |family| {
        var tries: u32 = 0;
        var next = first;
        while (next) |info| : (next = info.next) {
            if (info.family != family or tries == tries_per_family) continue;
            tries += 1;
            const fd = c.socket(family, linux.SOCK.STREAM | linux.SOCK.CLOEXEC, 0);
            if (fd < 0) continue;
            // On Linux the send timeout also limits connect().
            const limit: linux.timeval = .{ .sec = connect_seconds, .usec = 0 };
            _ = c.setsockopt(fd, linux.SOL.SOCKET, linux.SO.SNDTIMEO, &limit, @sizeOf(linux.timeval));
            if (c.connect(fd, info.addr.?, info.addrlen) == 0) return fd;
            _ = c.close(fd);
        }
    }
    return error.Connect;
}

/// The socket as the TLS client's input and output. It keeps the handshake's
/// records, for checkChain().
const Wire = struct {
    fd: c_int,
    reader: std.Io.Reader,
    writer: std.Io.Writer,
    records: []u8,
    recorded: usize = 0,
    recording: bool = true,

    fn stream(r: *std.Io.Reader, w: *std.Io.Writer, limit: std.Io.Limit) std.Io.Reader.StreamError!usize {
        _ = w;
        _ = limit;
        var none: [0][]u8 = .{};
        return readVec(r, &none);
    }

    fn readVec(r: *std.Io.Reader, data: [][]u8) std.Io.Reader.Error!usize {
        _ = data;
        const wire: *Wire = @alignCast(@fieldParentPtr("reader", r));
        const dest = r.buffer[r.end..];
        const n = while (true) {
            const n = c.read(wire.fd, dest.ptr, dest.len);
            if (!interrupted(n)) break n;
        };
        if (n < 0) return error.ReadFailed;
        if (n == 0) return error.EndOfStream;
        const got = dest[0..@intCast(n)];
        if (wire.recording) {
            if (got.len > wire.records.len - wire.recorded) return error.ReadFailed;
            @memcpy(wire.records[wire.recorded..][0..got.len], got);
            wire.recorded += got.len;
        }
        r.end += got.len;
        return 0;
    }

    fn drain(w: *std.Io.Writer, data: []const []const u8, splat: usize) std.Io.Writer.Error!usize {
        const wire: *Wire = @alignCast(@fieldParentPtr("writer", w));
        try wire.sendAll(w.buffered());
        var sent = w.end;
        for (data[0 .. data.len - 1]) |bytes| {
            try wire.sendAll(bytes);
            sent += bytes.len;
        }
        for (0..splat) |_| {
            try wire.sendAll(data[data.len - 1]);
            sent += data[data.len - 1].len;
        }
        return w.consume(sent);
    }

    fn sendAll(wire: *Wire, bytes: []const u8) std.Io.Writer.Error!void {
        var done: usize = 0;
        while (done < bytes.len) {
            const n = c.send(wire.fd, bytes[done..].ptr, bytes.len - done, linux.MSG.NOSIGNAL);
            if (interrupted(n)) continue;
            if (n <= 0) return error.WriteFailed;
            done += @intCast(n);
        }
    }
};

const Reply = union(enum) { body: []const u8, location: []const u8 };

fn get(url: Url, roots: *Certificate.Bundle, now: i64, cap: usize) Error!Reply {
    const record = tls.Client.min_buffer_len;
    const buffers = page.alloc(u8, 5 * record + max_handshake) catch return error.Internal;
    var wire: Wire = .{
        .fd = try dial(url),
        .reader = .{ .buffer = buffers[0..record], .seek = 0, .end = 0, .vtable = &.{ .stream = Wire.stream, .readVec = Wire.readVec } },
        .writer = .{ .buffer = buffers[record..][0..record], .vtable = &.{ .drain = Wire.drain } },
        .records = buffers[5 * record ..],
    };
    defer _ = c.close(wire.fd);

    var entropy: [tls.Client.Options.entropy_len]u8 = undefined;
    if (linux.getrandom(&entropy, entropy.len, 0) != entropy.len) return error.Internal;
    // Holds the handshake's keys, in memory only.
    var log_buffer: [2048]u8 = undefined;
    var log_writer: std.Io.Writer = .fixed(&log_buffer);
    var key_log: tls.Client.SslKeyLog = .{ .client_key_seq = 0, .server_key_seq = 0, .client_random = undefined, .writer = &log_writer };
    var lock: std.Io.RwLock = .init;
    var client = tls.Client.init(&wire.reader, &wire.writer, .{
        .host = .{ .explicit = url.host },
        // The lock is never contended, so its Io is never called.
        .ca = .{ .bundle = .{ .gpa = page, .io = std.Io.failing, .lock = &lock, .bundle = roots } },
        .write_buffer = buffers[2 * record ..][0..record],
        .read_buffer = buffers[3 * record ..][0 .. 2 * record],
        .entropy = &entropy,
        .realtime_now = .{ .nanoseconds = @as(i96, now) * std.time.ns_per_s },
        .ssl_key_log = &key_log,
    }) catch |err| return switch (err) {
        error.CertificateExpired, error.CertificateNotYetValid => error.CertDates,
        error.CertificateHostMismatch => error.CertHost,
        error.TlsCertificateNotVerified,
        error.CertificateIssuerMismatch,
        error.CertificateSignatureInvalid,
        error.CertificateSignatureInvalidLength,
        error.CertificateSignatureAlgorithmMismatch,
        error.CertificateSignatureAlgorithmUnsupported,
        => error.CertUntrusted,
        else => error.Tls,
    };
    wire.recording = false;
    if (client.tls_version != .tls_1_3) return error.Tls;
    const message = try certificateMessage(wire.records[0..wire.recorded], &client, log_writer.buffered());
    try checkChain(message, url.host, roots.*, now);
    client.ssl_key_log = null;

    // Nothing was sent to the server until here.
    client.writer.print("GET {s} HTTP/1.1\r\nHost: {s}", .{ url.path, url.host }) catch return error.Tls;
    if (!std.mem.eql(u8, url.port, "443")) client.writer.print(":{s}", .{url.port}) catch return error.Tls;
    client.writer.writeAll("\r\nUser-Agent: http-client/1.0\r\nAccept: text/plain, */*\r\n" ++
        "Accept-Encoding: identity\r\nConnection: close\r\n\r\n") catch return error.Tls;
    client.writer.flush() catch return error.Tls;
    wire.writer.flush() catch return error.Tls;
    return readReply(&client.reader, cap);
}

/// The Certificate message, decrypted again from the recorded handshake. The
/// TLS client has checked the whole handshake by now, so these are the bytes
/// it accepted.
fn certificateMessage(records: []const u8, client: *const tls.Client, log: []const u8) Error![]const u8 {
    const label = "SERVER_HANDSHAKE_TRAFFIC_SECRET ";
    const at = std.mem.find(u8, log, label) orelse return error.Tls;
    var words = std.mem.tokenizeAny(u8, log[at + label.len ..], " \n");
    _ = words.next();
    const secret_hex = words.next() orelse return error.Tls;

    const plain = page.alloc(u8, records.len) catch return error.Internal;
    var plain_len: usize = 0;
    switch (client.application_cipher) {
        inline else => |*p| {
            const P = @TypeOf(p.*);
            var secret: [P.Hash.digest_length]u8 = undefined;
            const decoded = std.fmt.hexToBytes(&secret, secret_hex) catch return error.Tls;
            if (decoded.len != secret.len) return error.Tls;
            const key = tls.hkdfExpandLabel(P.Hkdf, secret, "key", "", P.AEAD.key_length);
            const iv = tls.hkdfExpandLabel(P.Hkdf, secret, "iv", "", P.AEAD.nonce_length);
            const tag_len = P.AEAD.tag_length;
            var sequence: u64 = 0;
            var i: usize = 0;
            while (records.len - i >= tls.record_header_len) {
                const header = records[i..][0..tls.record_header_len];
                const len = std.mem.readInt(u16, header[3..5], .big);
                i += header.len;
                if (len > records.len - i) return error.Tls;
                const sealed = records[i..][0..len];
                i += len;
                // The rest is the server hello and a dummy cipher change.
                if (header[0] != @backingInt(tls.ContentType.application_data)) continue;
                if (len <= tag_len) return error.Tls;
                var nonce = iv;
                for (nonce[nonce.len - 8 ..], std.mem.toBytes(std.mem.nativeToBig(u64, sequence))) |*b, s| b.* ^= s;
                const inner = plain[plain_len..][0 .. len - tag_len];
                P.AEAD.decrypt(inner, sealed[0..inner.len], sealed[inner.len..][0..tag_len].*, header, nonce, key) catch return error.Tls;
                sequence += 1;
                const trimmed = std.mem.trimEnd(u8, inner, "\x00");
                if (trimmed.len == 0 or trimmed[trimmed.len - 1] != @backingInt(tls.ContentType.handshake)) return error.Tls;
                plain_len += trimmed.len - 1;

                var m: usize = 0;
                while (plain_len - m >= 4) {
                    const size = std.mem.readInt(u24, plain[m + 1 ..][0..3], .big);
                    if (size > plain_len - m - 4) break;
                    if (plain[m] == @backingInt(tls.HandshakeType.certificate)) return plain[m + 4 ..][0..size];
                    m += 4 + size;
                }
            }
        },
    }
    return error.Tls;
}

/// Walks the server's chain up to a root and checks each certificate for the
/// part it plays (RFC 5280, 6.1): the first for a server of this name, the
/// others as authorities.
fn checkChain(message: []const u8, host: []const u8, roots: Certificate.Bundle, now: i64) Error!void {
    if (message.len < 4 or message[0] != 0) return error.Tls;
    var rest = message[4..];
    if (rest.len != std.mem.readInt(u24, message[1..4], .big)) return error.Tls;
    var previous: ?Certificate.Parsed = null;
    var depth: usize = 0;
    while (rest.len > 0) : (depth += 1) {
        const bytes = try take(u24, &rest);
        _ = try take(u16, &rest);
        const cert = (Certificate{ .buffer = bytes, .index = 0 }).parse() catch return error.CertUntrusted;
        if (cert.signature_algorithm == .sha1WithRSAEncryption) return error.CertUntrusted;
        if (previous) |subject| {
            subject.verify(cert, now) catch return error.CertUntrusted;
        } else {
            if (cert.subjectAltName().len == 0) return error.CertHost;
            cert.verifyHostName(host) catch return error.CertHost;
        }
        if (!try mayServe(bytes, depth)) return error.CertUntrusted;
        if (roots.verify(cert, now)) |_| return else |err| switch (err) {
            error.CertificateIssuerNotFound => {},
            error.CertificateExpired, error.CertificateNotYetValid => return error.CertDates,
            else => return error.CertUntrusted,
        }
        previous = cert;
    }
    return error.CertUntrusted;
}

fn take(comptime Length: type, rest: *[]const u8) Error![]const u8 {
    const prefix = @divExact(@bitSizeOf(Length), 8);
    if (rest.len < prefix) return error.Tls;
    const len = std.mem.readInt(Length, rest.*[0..prefix], .big);
    if (len > rest.len - prefix) return error.Tls;
    defer rest.* = rest.*[prefix + len ..];
    return rest.*[prefix..][0..len];
}

const Element = struct {
    tag: u8,
    body: []const u8,

    fn next(rest: *[]const u8) Error!Element {
        const bytes = rest.*;
        if (bytes.len < 2 or (bytes[1] >= 0x80 and bytes.len - 2 < bytes[1] & 0x7f)) return error.CertUntrusted;
        const found = der.Element.parse(bytes, 0) catch return error.CertUntrusted;
        if (found.slice.end > bytes.len) return error.CertUntrusted;
        rest.* = bytes[found.slice.end..];
        return .{ .tag = bytes[0], .body = bytes[found.slice.start..found.slice.end] };
    }
};

/// Whether the certificate may be `depth` places above the server's own, which
/// is 0. An unknown critical extension, such as a limit on names, refuses it.
fn mayServe(bytes: []const u8, depth: usize) Error!bool {
    var rest = bytes;
    rest = (try Element.next(&rest)).body; // Certificate
    rest = (try Element.next(&rest)).body; // TBSCertificate
    var authority = false;
    while (rest.len > 0) {
        const field = try Element.next(&rest);
        if (field.tag != 0xa3) continue;
        var wrapped = field.body;
        var extensions = (try Element.next(&wrapped)).body;
        while (extensions.len > 0) {
            var extension = (try Element.next(&extensions)).body;
            const oid = (try Element.next(&extension)).body;
            var value = try Element.next(&extension);
            const critical = value.tag == 0x01 and value.body.len == 1 and value.body[0] != 0;
            if (value.tag == 0x01) value = try Element.next(&extension);
            var inner = value.body;

            if (std.mem.eql(u8, oid, &.{ 0x55, 0x1d, 0x13 })) { // basic constraints
                var fields = (try Element.next(&inner)).body;
                if (fields.len == 0) continue;
                const is_ca = try Element.next(&fields);
                authority = is_ca.tag == 0x01 and is_ca.body.len == 1 and is_ca.body[0] != 0;
                if (fields.len > 0 and depth > 0) {
                    const below = (try Element.next(&fields)).body;
                    if (below.len != 1 or below[0] >= 0x80 or below[0] < depth - 1) return false;
                }
            } else if (std.mem.eql(u8, oid, &.{ 0x55, 0x1d, 0x0f })) { // key usage
                const bits = (try Element.next(&inner)).body;
                if (bits.len < 2) return false;
                // Signing certificates for an authority, signing for a server.
                if (bits[1] & @as(u8, if (depth > 0) 0x04 else 0x80) == 0) return false;
            } else if (std.mem.eql(u8, oid, &.{ 0x55, 0x1d, 0x25 })) { // extended key usage
                var uses = (try Element.next(&inner)).body;
                var server = false;
                while (uses.len > 0) {
                    const use = (try Element.next(&uses)).body;
                    server = server or std.mem.eql(u8, use, &.{ 0x2b, 6, 1, 5, 5, 7, 3, 1 }) or
                        std.mem.eql(u8, use, &.{ 0x55, 0x1d, 0x25, 0 });
                }
                if (!server) return false;
            } else if (critical and !std.mem.eql(u8, oid, &.{ 0x55, 0x1d, 0x11 }) and
                !std.mem.eql(u8, oid, &.{ 0x55, 0x1d, 0x20 }))
            {
                return false;
            }
        }
    }
    return depth == 0 or authority;
}

const Head = struct {
    status: u16,
    size: usize,
    length: ?usize = null,
    chunked: bool = false,
    location: []const u8 = "",

    fn parse(bytes: []const u8) Error!?Head {
        const end = std.mem.find(u8, bytes, "\r\n\r\n") orelse {
            return if (bytes.len > max_head) error.Http else null;
        };
        if (end > max_head) return error.Http;
        var lines = std.mem.splitSequence(u8, bytes[0..end], "\r\n");
        const first = lines.first();
        if (first.len < 12 or !std.mem.startsWith(u8, first, "HTTP/1.") or first[8] != ' ') return error.Http;
        var head: Head = .{ .size = end + 4, .status = std.fmt.parseInt(u16, first[9..12], 10) catch return error.Http };
        while (lines.next()) |line| {
            const colon = std.mem.findScalar(u8, line, ':') orelse return error.Http;
            const name = line[0..colon];
            const value = std.mem.trim(u8, line[colon + 1 ..], " \t");
            if (std.ascii.eqlIgnoreCase(name, "content-length")) {
                if (head.length != null) return error.Http;
                for (value) |ch| if (!std.ascii.isDigit(ch)) return error.Http;
                head.length = std.fmt.parseInt(usize, value, 10) catch return error.Http;
            } else if (std.ascii.eqlIgnoreCase(name, "transfer-encoding")) {
                if (head.chunked or !std.ascii.eqlIgnoreCase(value, "chunked")) return error.Http;
                head.chunked = true;
            } else if (std.ascii.eqlIgnoreCase(name, "content-encoding")) {
                if (!std.ascii.eqlIgnoreCase(value, "identity")) return error.Http;
            } else if (std.ascii.eqlIgnoreCase(name, "location")) {
                head.location = value;
            }
        }
        return head;
    }
};

fn readReply(r: *std.Io.Reader, cap: usize) Error!Reply {
    // Room for the head, and for chunk sizes around a body of cap bytes.
    const bytes = page.alloc(u8, 2 * max_head + 2 * cap) catch return error.Internal;
    const joined = page.alloc(u8, cap) catch return error.Internal;
    var len: usize = 0;
    var ended = false;
    while (true) {
        if (try Head.parse(bytes[0..len])) |head| {
            switch (head.status) {
                200 => {},
                301, 302, 303, 307, 308 => return if (head.location.len > 0) .{ .location = head.location } else error.Redirect,
                else => return error.Http,
            }
            const body = bytes[head.size..len];
            if (head.chunked) {
                if (try dechunk(body, joined)) |whole| return .{ .body = whole };
            } else if (head.length) |length| {
                if (length > cap) return error.TooLarge;
                if (body.len >= length) return .{ .body = body[0..length] };
            } else {
                if (body.len > cap) return error.TooLarge;
                // Only TLS's own end of data gets here, so it is not cut short.
                if (ended) return .{ .body = body };
            }
        }
        if (ended) return error.Http;
        r.fillMore() catch |err| switch (err) {
            error.EndOfStream => ended = true,
            error.ReadFailed => return error.Tls,
        };
        const got = r.buffered();
        if (got.len > bytes.len - len) return error.TooLarge;
        @memcpy(bytes[len..][0..got.len], got);
        len += got.len;
        r.toss(got.len);
    }
}

/// The joined chunks, or null while more has to come.
fn dechunk(bytes: []const u8, out: []u8) Error!?[]const u8 {
    var rest = bytes;
    var len: usize = 0;
    while (true) {
        const end = std.mem.find(u8, rest, "\r\n") orelse return null;
        const line = rest[0..end];
        const digits = std.mem.trimEnd(u8, line[0 .. std.mem.findScalar(u8, line, ';') orelse line.len], " \t");
        if (digits.len == 0 or digits.len > 8) return error.Http;
        for (digits) |ch| if (!std.ascii.isHex(ch)) return error.Http;
        const size = std.fmt.parseInt(usize, digits, 16) catch return error.Http;
        if (size == 0) return out[0..len];
        if (size > out.len - len) return error.TooLarge;
        rest = rest[end + 2 ..];
        if (rest.len < size + 2) return null;
        if (!std.mem.eql(u8, rest[size..][0..2], "\r\n")) return error.Http;
        @memcpy(out[len..][0..size], rest[0..size]);
        len += size;
        rest = rest[size + 2 ..];
    }
}

// -- Tests: `zig test`, see solar_test.cpp. A normal build has
// -- neither the function that takes other roots nor any reference to it.

comptime {
    if (builtin.is_test) @export(&testGet, .{ .name = "aether_https_get_test" });
}

fn testGet(url: [*:0]const u8, roots: [*:0]const u8, now: i64, out: [*]u8, cap: usize, timeout_ms: c_int) callconv(.c) c_int {
    return request(std.mem.span(url), std.mem.span(roots), now, out[0..cap], timeout_ms);
}

test "every built-in root is usable" {
    const roots = try loadRoots(shipped_roots, wallSeconds());
    try std.testing.expectEqual(std.mem.count(u8, shipped_roots, "-----BEGIN"), roots.map.count());
}

test "solar_test.cpp" {
    const extra = struct {
        extern fn solar_test_main() c_int;
    };
    try std.testing.expectEqual(0, extra.solar_test_main());
}
