// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
// Adapted from ioswine 6abc931e tests/apps/NetProbe/{FixtureAPI.h,main.m}.
// Only NSURLSession may connect to the local fixture.
#include <stddef.h>
#include <stdint.h>

typedef struct dispatch_semaphore_s *dispatch_semaphore_t;
extern dispatch_semaphore_t dispatch_semaphore_create(long);
extern long dispatch_semaphore_wait(dispatch_semaphore_t, uint64_t);
extern long dispatch_semaphore_signal(dispatch_semaphore_t);
extern uint64_t dispatch_time(uint64_t, int64_t);
extern long write(int, const void *, size_t);

__attribute__((objc_root_class))
@interface NSObject
+ (Class)class;
- (_Bool)isKindOfClass:(Class)cls;
- (_Bool)isEqual:(id)other;
@end
@interface NSString : NSObject
+ (instancetype)stringWithFormat:(NSString *)format, ...;
@end
@interface NSDictionary : NSObject
+ (instancetype)dictionary;
- (size_t)count;
- (id)objectForKey:(id)key;
@end
@class NSData;
@interface NSError : NSObject
- (long)code;
- (NSString *)domain;
@end
@interface NSJSONSerialization : NSObject
+ (id)JSONObjectWithData:(NSData *)data options:(unsigned long)options error:(NSError **)error;
@end
@interface NSURL : NSObject
+ (instancetype)URLWithString:(NSString *)s;
@end
@interface NSURLResponse : NSObject
@end
@interface NSHTTPURLResponse : NSURLResponse
- (long)statusCode;
@end
@interface NSURLSessionConfiguration : NSObject
+ (instancetype)ephemeralSessionConfiguration;
- (void)setConnectionProxyDictionary:(NSDictionary *)dict;
- (void)setTimeoutIntervalForResource:(double)seconds;
@end
@interface NSURLSessionDataTask : NSObject
- (void)resume;
@end
@interface NSURLSession : NSObject
+ (instancetype)sessionWithConfiguration:(NSURLSessionConfiguration *)configuration;
- (NSURLSessionDataTask *)dataTaskWithURL:(NSURL *)url
                        completionHandler:(void (^)(NSData *, NSURLResponse *, NSError *))handler;
- (void)invalidateAndCancel;
@end

static int checkResponse(NSData *data, NSURLResponse *response, NSError *error) {
    if (error && [[error domain] isEqual:@"NSURLErrorDomain"] && [error code] == -1202)
        return 10; // NSURLErrorServerCertificateUntrusted
    // A refused nonblocking connect may surface as CannotConnectToHost or
    // NetworkConnectionLost. The host test checks the underlying SO_ERROR.
    if (error && [[error domain] isEqual:@"NSURLErrorDomain"] &&
        ([error code] == -1004 || [error code] == -1005)) return 9;
    if (error || !data) return 5;
    if (![response isKindOfClass:[NSHTTPURLResponse class]] ||
        [(NSHTTPURLResponse *)response statusCode] != 200) return 6;
    id json = [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL];
    if (![json isKindOfClass:[NSDictionary class]] || [json count] != 1 ||
        ![[json objectForKey:@"fixture"] isEqual:@"ioswine-loopback-v1"]) return 7;
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 2 && argc != 3) return 1;
    const char *host = argc == 3 ? argv[2] : "4";
    unsigned port = 0;
    for (const char *p = argv[1]; *p; ++p) {
        if (*p < '0' || *p > '9') return 1;
        port = port * 10 + (*p - '0');
        if (port > 65535) return 1;
    }
    if (!port) return 1;
    @autoreleasepool {
        // The completion can still run after a timeout and cancellation.
        static dispatch_semaphore_t finished;
        static int result;
        NSString *format;
        if (host[0] == '4' && !host[1]) format = @"http://127.0.0.1:%u/fixture.json";
        else if (host[0] == '6' && !host[1]) format = @"http://[::1]:%u/fixture.json";
        else if (!__builtin_strcmp(host, "localhost")) format = @"http://localhost:%u/fixture.json";
        else if (!__builtin_strcmp(host, "tls")) format = @"https://localhost:%u/fixture.json";
        else if (!__builtin_strcmp(host, "tls4")) format = @"https://127.0.0.1:%u/fixture.json";
        else return 1;
        NSURL *url = [NSURL URLWithString:[NSString stringWithFormat:format, port]];
        NSURLSessionConfiguration *config = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        finished = dispatch_semaphore_create(0);
        if (!url || !config || !finished) return 2;
        [config setConnectionProxyDictionary:[NSDictionary dictionary]];
        [config setTimeoutIntervalForResource:8];
        NSURLSession *session = [NSURLSession sessionWithConfiguration:config];
        NSURLSessionDataTask *task = [session dataTaskWithURL:url
            completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
                result = checkResponse(data, response, error);
                dispatch_semaphore_signal(finished);
            }];
        if (!task) return 3;
        [task resume];
        long timedOut = dispatch_semaphore_wait(finished, dispatch_time(0, 8000000000LL));
        [session invalidateAndCancel];
        if (timedOut) return 4;
        if (result) return result;
    }
    static const char ok[] = "urlsession ok\n";
    return write(1, ok, sizeof ok - 1) == sizeof ok - 1 ? 0 : 8;
}
