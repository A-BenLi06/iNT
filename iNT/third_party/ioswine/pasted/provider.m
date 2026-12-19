// SPDX-License-Identifier: MIT
// Adapted from ioswine 6abc931e guest/pasteboard/provider.m.
// Copyright (c) 2026 ioswine contributors. See ../LICENSE.
#import "provider.h"

// Same bound as ioswine's IWPB_MAX_TEXT_BYTES, without the host bridge.
enum { maxTextBytes = 256 * 1024 };

/* A listener endpoint alone does not retain UIKit's collection/loaders. */
NSXPCConnection *connectProvider(NSXPCListenerEndpoint *endpoint, int owner) {
    if (!endpoint) return nil;
    NSXPCInterface *interface = PBNewDataProviderXPCInterface();
    if (!interface) return nil;
    NSXPCConnection *connection = [[NSXPCConnection alloc] initWithListenerEndpoint:endpoint];
    [connection setRemoteObjectInterface:interface];
    [connection resume];
    __block BOOL connected = NO;
    id<IOSWineProviderProxy> proxy = [connection synchronousRemoteObjectProxyWithErrorHandler:^(NSError *e) {
        (void)e;
    }];
    [proxy helloCompletionBlock:^{ connected = YES; }];
    if (connected && connection.processIdentifier == owner) return connection;
    [connection invalidate];
    return nil;
}

NSData *fetchProviderBytes(NSXPCConnection *provider, NSUInteger index, NSString *type,
                           NSError * __strong *errorOut) {
    __block NSData *bytes = nil;
    __block NSError *failure = nil;
    __block NSUUID *cleanup = nil;
    id<IOSWineProviderProxy> proxy = [provider synchronousRemoteObjectProxyWithErrorHandler:^(NSError *e) {
        failure = e;
    }];
    [proxy loadRepresentationForItemAtIndex:index type:type completionBlock:
      ^(NSData *data, PBSecurityScopedURLWrapper *url, NSError *error, NSUUID *token) {
        if (!url && data.length <= maxTextBytes) bytes = data;
        failure = error;
        cleanup = token;
    }];
    if (cleanup) [proxy callCleanupBlockWithUUID:cleanup];
    if (errorOut) *errorOut = failure;
    return failure ? nil : bytes;
}

int pastedLookup(void) {
    mach_port_t port = 0;
    int kr = bootstrap_look_up(bootstrap_port, "com.apple.pasteboard.pasted", &port);
    if (port && mach_port_deallocate(mach_task_self_, port)) return -1;
    return ((!kr) == (port != 0)) ? kr : -1;
}
