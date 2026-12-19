// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
// Adapted from ioswine 6abc931e tests/apps/NetProbe/main.m (trust_probe)
// and tests/apps/NetProbe/trust-bridge/run.py (expected OSStatus errors).
#include <stddef.h>

extern int printf(const char *, ...);
extern int fflush(void *);
extern int strcmp(const char *, const char *);
extern void CFRelease(const void *);

__attribute__((objc_root_class))
@interface NSObject
- (_Bool)isEqual:(id)other;
@end
@interface NSString : NSObject
- (const char *)UTF8String;
@end
@interface NSData : NSObject
+ (instancetype)dataWithContentsOfFile:(NSString *)path;
@end
@interface NSArray : NSObject
+ (instancetype)arrayWithObject:(id)object;
@end
@interface NSDate : NSObject
+ (instancetype)dateWithTimeIntervalSinceReferenceDate:(double)seconds;
@end
@interface NSError : NSObject
- (NSString *)domain;
- (long)code;
@end

extern id SecCertificateCreateWithData(const void *, NSData *);
extern double SecCertificateNotValidAfter(id);
extern void *SecPolicyCreateSSL(_Bool, NSString *);
extern int SecTrustCreateWithCertificates(id, const void *, void **);
extern int SecTrustSetNetworkFetchAllowed(void *, _Bool);
extern int SecTrustSetAnchorCertificates(void *, NSArray *);
extern int SecTrustSetAnchorCertificatesOnly(void *, _Bool);
extern int SecTrustSetVerifyDate(void *, NSDate *);
extern _Bool SecTrustEvaluateWithError(void *, NSError **);

static id certificate(NSString *path) {
    NSData *der = [NSData dataWithContentsOfFile:path];
    id cert = der ? SecCertificateCreateWithData(NULL, der) : NULL;
    if (!cert) printf("trust %s DER: %s\n", der ? "invalid" : "missing", [path UTF8String]);
    return cert;
}

static int probe(const char *mode) {
    _Bool ca = !strcmp(mode, "ca"), useDefault = !strcmp(mode, "default");
    _Bool wrong = !strcmp(mode, "wrong"), expired = !strcmp(mode, "expired");
    if (!ca && !useDefault && !wrong && !expired) return 1;

    int result = 2;
    id leaf = certificate(@"/Data/Documents/leaf.der");
    id root = useDefault ? NULL : certificate(@"/Data/Documents/ca.der");
    void *policy = NULL, *trust = NULL;
    NSError *error = NULL;
    if (!leaf || (!useDefault && !root)) goto done;
    policy = SecPolicyCreateSSL(1, wrong ? @"wrong.invalid" : @"localhost");
    if (!policy) {
        printf("trust SecPolicyCreateSSL failed\n");
        goto done;
    }

    // One fresh trust object per process. No issuer downloads or store changes.
    result = 3;
#define CHECK(call) do { int status = (call); if (status) { \
    printf("trust %s status=%d\n", #call, status); goto done; } } while (0)
    CHECK(SecTrustCreateWithCertificates(leaf, policy, &trust));
    if (!trust) {
        printf("trust missing SecTrust object\n");
        goto done;
    }
    CHECK(SecTrustSetNetworkFetchAllowed(trust, 0));
    if (root) {
        CHECK(SecTrustSetAnchorCertificates(trust, [NSArray arrayWithObject:root]));
        CHECK(SecTrustSetAnchorCertificatesOnly(trust, 1));
    }
    if (expired) {
        double after = SecCertificateNotValidAfter(leaf) + 1;
        NSDate *date = [NSDate dateWithTimeIntervalSinceReferenceDate:after];
        if (!date) {
            printf("trust invalid verification date\n");
            goto done;
        }
        CHECK(SecTrustSetVerifyDate(trust, date));
    }
#undef CHECK

    _Bool accepted = SecTrustEvaluateWithError(trust, &error);
    NSString *domain = [error domain];
    long code = [error code];
    printf("trust mode=%s accepted=%d domain=%s code=%ld\n", mode, accepted,
           [domain UTF8String] ?: "(none)", code);
    // A missing trust service or an unrelated policy failure must fail the test.
    result = 4;
    if (ca) {
        if (accepted && !error) result = 0;
    } else if (!accepted && [domain isEqual:@"NSOSStatusErrorDomain"]) {
        if (useDefault && (code == -25318 || code == -67843)) result = 0;
        if (wrong && code == -67602) result = 0;
        if (expired && code == -67818) result = 0;
    }
done:
    if (error) CFRelease(error);
    if (trust) CFRelease(trust);
    if (policy) CFRelease(policy);
    if (root) CFRelease(root);
    if (leaf) CFRelease(leaf);
    return result;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        int result = argc == 2 ? probe(argv[1]) : 1;
        if (result == 1) printf("usage: trust ca|default|wrong|expired\n");
        fflush(NULL);
        return result;
    }
}
