// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
// Adapted from ioswine 6abc931e tests/apps/NetProbe/{FixtureAPI.h,main.m}.
// Give Core Foundation a connected loopback socket so no resolver is involved.
#include <stddef.h>
#include <stdint.h>

enum { AF_INET = 2, SOCK_STREAM = 1 };
extern int socket(int, int, int);
extern int connect(int, const void *, unsigned);
extern int close(int);
extern long write(int, const void *, size_t);
extern int memcmp(const void *, const void *, size_t);

typedef struct __CFReadStream *CFReadStreamRef;
typedef struct __CFWriteStream *CFWriteStreamRef;
extern void CFStreamCreatePairWithSocket(const void *, int, CFReadStreamRef *, CFWriteStreamRef *);
extern void CFRelease(const void *);

__attribute__((objc_root_class))
@interface NSObject
+ (Class)class;
- (_Bool)isKindOfClass:(Class)cls;
- (_Bool)isEqual:(id)other;
@end
@interface NSStream : NSObject
- (void)open;
- (void)close;
@end
@interface NSInputStream : NSStream
- (long)read:(uint8_t *)buffer maxLength:(size_t)length;
@end
@interface NSOutputStream : NSStream
- (long)write:(const uint8_t *)buffer maxLength:(size_t)length;
@end
@interface NSData : NSObject
+ (instancetype)dataWithBytes:(const void *)bytes length:(size_t)length;
@end
@interface NSDictionary : NSObject
- (size_t)count;
- (id)objectForKey:(id)key;
@end
@interface NSJSONSerialization : NSObject
+ (id)JSONObjectWithData:(NSData *)data options:(unsigned long)options error:(id *)error;
@end

static int fetch(NSInputStream *input, NSOutputStream *output) {
    [input open];
    [output open];
    static const uint8_t request[] = "GET /fixture.json HTTP/1.0\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    for (size_t sent = 0; sent < sizeof request - 1;) {
        long n = [output write:request + sent maxLength:sizeof request - 1 - sent];
        if (n <= 0) return 5;
        sent += n;
    }

    // Require EOF and parse the complete body, including any later reads.
    uint8_t response[4096];
    size_t used = 0;
    for (;;) {
        if (used == sizeof response) return 6;
        long n = [input read:response + used maxLength:sizeof response - used];
        if (n < 0) return 7;
        if (!n) break;
        used += n;
    }
    if (used < 13 || (memcmp(response, "HTTP/1.0 200 ", 13) &&
                      memcmp(response, "HTTP/1.1 200 ", 13))) return 8;
    size_t i = 13;
    while (i + 4 <= used && memcmp(response + i, "\r\n\r\n", 4)) ++i;
    if (i + 4 >= used) return 9;
    NSData *body = [NSData dataWithBytes:response + i + 4 length:used - i - 4];
    id json = [NSJSONSerialization JSONObjectWithData:body options:0 error:NULL];
    if (![json isKindOfClass:[NSDictionary class]] || [json count] != 1 ||
        ![[json objectForKey:@"fixture"] isEqual:@"ioswine-loopback-v1"]) return 10;
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 2) return 1;
    unsigned port = 0;
    for (const char *p = argv[1]; *p; ++p) {
        if (*p < '0' || *p > '9') return 1;
        port = port * 10 + (*p - '0');
        if (port > 65535) return 1;
    }
    if (!port) return 1;
    const uint8_t server[16] = {16, AF_INET, port >> 8, port, 127, 0, 0, 1};
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 2;
    int result = 3;
    if (!connect(fd, server, sizeof server)) {
        @autoreleasepool {
            CFReadStreamRef reader = NULL;
            CFWriteStreamRef writer = NULL;
            CFStreamCreatePairWithSocket(NULL, fd, &reader, &writer);
            NSInputStream *input = (NSInputStream *)reader;
            NSOutputStream *output = (NSOutputStream *)writer;
            result = input && output ? fetch(input, output) : 4;
            [input close];
            [output close];
            if (reader) CFRelease(reader);
            if (writer) CFRelease(writer);
        }
    }
    if (close(fd) && !result) return 11;
    if (result) return result;
    return write(1, "stream ok\n", 10) == 10 ? 0 : 12;
}
