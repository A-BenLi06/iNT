// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
// Adapted from ioswine 6abc931e tests/apps/NetProbe/main.m (trust_probe).
#include <stddef.h>

extern int printf(const char *, ...);
extern int fflush(void *);
extern int strcmp(const char *, const char *);
extern void CFRelease(const void *);
typedef void *pthread_t;
extern int pthread_create(pthread_t *, const void *, void *(*)(void *), void *);
extern int pthread_join(pthread_t, void **);

__attribute__((objc_root_class))
@interface NSObject
+ (Class)class;
- (_Bool)isKindOfClass:(Class)cls;
- (_Bool)isEqual:(id)object;
@end
@interface NSString : NSObject
- (const char *)UTF8String;
@end
@interface NSData : NSObject
- (size_t)length;
@end
@interface NSArray : NSObject
- (size_t)count;
- (id)objectAtIndex:(size_t)index;
- (_Bool)containsObject:(id)object;
@end
@interface NSMutableArray : NSArray
+ (instancetype)array;
- (void)addObject:(id)object;
@end
@interface NSDictionary : NSObject
+ (instancetype)dictionaryWithContentsOfFile:(NSString *)path;
- (id)objectForKey:(id)key;
@end
@interface NSDate : NSObject
@end
@interface NSError : NSObject
- (NSString *)domain;
- (long)code;
@end

extern id SecCertificateCreateWithData(const void *, NSData *);
extern NSData *SecCertificateCopyData(id);
extern void *SecPolicyCreateSSL(_Bool, NSString *);
extern int SecTrustCreateWithCertificates(NSArray *, const void *, void **);
extern int SecTrustSetNetworkFetchAllowed(void *, _Bool);
extern int SecTrustSetKeychainsAllowed(void *, _Bool);
extern int SecTrustSetVerifyDate(void *, NSDate *);
extern _Bool SecTrustEvaluateWithError(void *, NSError **);
extern NSArray *SecTrustCopyCertificateChain(void *);

// The terminal anchor must come from the guest store. A cross-signed
// intermediate need not produce the same path as on the capturing host.
static _Bool check_chain(void *trust, NSArray *peer) {
    NSArray *chain = SecTrustCopyCertificateChain(trust);
    size_t n = [chain count];
    NSData *leaf = n ? SecCertificateCopyData([chain objectAtIndex:0]) : NULL;
    NSData *root = n > 1 ? SecCertificateCopyData([chain objectAtIndex:n - 1]) : NULL;
    _Bool valid = [leaf isEqual:[peer objectAtIndex:0]] && [root length] && ![peer containsObject:root];
    if (leaf) CFRelease(leaf);
    if (root) CFRelease(root);
    if (chain) CFRelease(chain);
    return valid;
}

static int probe(const char *mode, unsigned scope) {
    _Bool wrong = !strcmp(mode, "wrong"), expired = !strcmp(mode, "expired");
    _Bool incomplete = !strcmp(mode, "incomplete");
    if (!wrong && !expired && !incomplete && strcmp(mode, "valid")) return 1;
    NSDictionary *fixture = [NSDictionary dictionaryWithContentsOfFile:@"/Data/Documents/public-chain.plist"];
    NSArray *peer = [fixture objectForKey:@"peer"];
    NSDate *date = [fixture objectForKey:expired ? @"expired" : @"date"];
    if (![peer isKindOfClass:[NSArray class]] || [peer count] < 2 || [peer count] > 8 ||
        ![date isKindOfClass:[NSDate class]]) return 24;
    NSMutableArray *certs = [NSMutableArray array];
    size_t count = incomplete ? 1 : [peer count];
    for (size_t i = 0; i < count; ++i) {
        NSData *der = [peer objectAtIndex:i];
        if (![der isKindOfClass:[NSData class]] || ![der length] || [der length] > 65536) return 24;
        id cert = SecCertificateCreateWithData(NULL, der);
        if (!cert) return 24;
        [certs addObject:cert];
        CFRelease(cert);
    }
    void *policy = SecPolicyCreateSSL(1, wrong ? @"wrong.invalid" : @"jsonplaceholder.typicode.com");
    if (!policy || !certs) return 24;
    void *trust = NULL;
    NSError *error = NULL;
    int status = SecTrustCreateWithCertificates(certs, policy, &trust);
    CFRelease(policy);
    if (!status && trust) status = SecTrustSetNetworkFetchAllowed(trust, 0);
    if (!status && trust && scope) status = SecTrustSetKeychainsAllowed(trust, scope == 2);
    if (!status && trust) status = SecTrustSetVerifyDate(trust, date);
    if (status || !trust) {
        printf("public trust setup status=%d\n", status);
        if (trust) CFRelease(trust);
        return 24;
    }
    _Bool accepted = SecTrustEvaluateWithError(trust, &error);
    printf("public trust mode=%s certs=%zu accepted=%d domain=%s code=%ld\n", mode, count, accepted,
           [[error domain] UTF8String] ?: "(none)", [error code]);
    int result = accepted ? (check_chain(trust, peer) ? 0 : 23) : 25;
    if (error) CFRelease(error);
    CFRelease(trust);
    return result;
}

static void *wrong_name(void *arg) {
    @autoreleasepool {
        *(int *)arg = probe("wrong", 0);
    }
    return NULL;
}

static int parallel(void) {
    // Use distinct SecTrust objects and real guest threads. The second
    // evaluation must be submitted while the first is waiting on trustd.
    pthread_t thread;
    int rejected = 0;
    if (pthread_create(&thread, NULL, wrong_name, &rejected)) return 26;
    int accepted = probe("valid", 0);
    if (pthread_join(thread, NULL)) return 27;
    return accepted == 0 && rejected == 25 ? 0 : 28;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        _Bool scoped = (argc == 3 || argc == 4) && !strcmp(argv[1], "scoped");
        if (argc != 2 && !scoped) return 1;
        const char *mode = argv[scoped ? 2 : 1];
        int result = !scoped && !strcmp(mode, "parallel") ? parallel() : probe(mode, scoped);
        fflush(NULL);
        if (argc == 4 && (result == 0 || result == 25) && !strcmp(argv[3], "hold")) {
            extern int open(const char *, int, ...);
            extern int close(int);
            extern long write(int, const void *, size_t);
            extern int usleep(unsigned);
            int marker = open("/Data/ready", 0xA01, 0600);
            const char status = result == 0 ? '0' : '1';
            if (marker < 0 || write(marker, &status, 1) != 1 || close(marker)) return 30;
            for (unsigned i = 0; i < 600; ++i) {
                int fd = open("/Data/continue", 0);
                if (fd >= 0) {
                    close(fd);
                    int again = probe(mode, 1);
                    if (!strcmp(mode, "wrong") && again == 25) {
                        int blocked = probe(mode, 2);
                        if (blocked != 25) return 31;
                    }
                    fflush(NULL);
                    return again;
                }
                usleep(50000);
            }
            return 29;
        }
        return result;
    }
}
