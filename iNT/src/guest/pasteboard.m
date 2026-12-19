// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from ioswine 6abc931e tests/apps/PasteboardProbe/pasted/service.m
// and guest/pasteboard/pasted.m (MIT, Copyright (c) 2026 ioswine contributors,
// see third_party/ioswine/LICENSE).
#import "provider.h"

typedef void (^LookupReply)(PBItemCollection *, NSError *);
typedef void (^SaveReply)(PBSaveResponse *, NSError *);
typedef void (^ItemReply)(NSData *, PBSecurityScopedURLWrapper *, PBResponseMetadata *, NSError *);

// Retain the writer's anonymous listener through a live provider connection.
// The value stays with the writer until the reader requests a representation.
@interface IUWPSavedBoard : NSObject
@property(nonatomic,strong) PBItemCollection *collection;
@property(nonatomic,strong) NSXPCConnection *provider;
@property(nonatomic) int writer;
@end
@implementation IUWPSavedBoard
- (void)dealloc { [_provider invalidate]; }
@end

// Reject the whole item if it also offers a file, URL or rich representation.
static BOOL plainText(PBItem *item) {
    NSArray *types = item.availableTypes;
    if (!types.count || types.count > 5) return NO;
    for (NSUInteger i = 0; i < types.count; ++i) {
        NSString *type = types[i];
        if (![@"public.utf8-plain-text" isEqualToString:type] &&
            ![@"public.plain-text" isEqualToString:type] &&
            ![@"public.text" isEqualToString:type] &&
            ![@"public.utf16-plain-text" isEqualToString:type] &&
            ![@"public.utf16-external-plain-text" isEqualToString:type]) return NO;
        if ([item visibilityForType:type] || [item preferredRepresentationForType:type]) return NO;
    }
    return YES;
}

static NSXPCListener *listener;
enum { general = 0, boardCount = 1 + 16 };

@interface IUWPSharedGeneral : NSObject
@property(nonatomic,strong) IUWPSavedBoard *board;
@property(nonatomic) long changes;
@property(nonatomic) unsigned long long state;
@end
@implementation IUWPSharedGeneral
@end

@interface IUWPPasted : NSObject {
    NSXPCConnection *peer;
    int ownerPid;
    IUWPSavedBoard *boards[boardCount];
    unsigned long long state;
    IUWPSharedGeneral *sharedGeneral;
    BOOL live;
}
- (void)useSharedGeneral:(IUWPSharedGeneral *)shared owner:(int)pid;
- (void)disconnectSharedPeer;
@end

@implementation IUWPPasted
// PBServerConnection uses one peer. Foundation serializes requests on that
// connection. Keep the boards alive if the framework reconnects.
- (BOOL)listener:(NSXPCListener *)sender shouldAcceptNewConnection:(NSXPCConnection *)connection {
    if (sender != listener || !connection) return NO;
    int pid = connection.processIdentifier;
#ifdef IUWP_PASTED_WORKER
    if (pid <= 1) return NO;
#else
    if (pid != getpid()) return NO;
#endif
    NSXPCInterface *interface = PBNewClientToServerXPCInterface();
    if (!interface) return NO;
    @synchronized (self) {
        if (peer || (ownerPid && ownerPid != pid)) return NO;
        ownerPid = pid;
        peer = connection;
    }
    [connection setInvalidationHandler:^{ @synchronized (self) { self->peer = nil; } }];
    [connection setExportedInterface:interface];
    [connection setExportedObject:self];
    [connection resume];
    return YES;
}

- (void)helloCompletionBlock:(void (^)(void))reply { reply(); }

- (void)useSharedGeneral:(IUWPSharedGeneral *)shared owner:(int)pid {
    sharedGeneral = shared;
    ownerPid = pid;
    live = YES;
}

- (void)disconnectSharedPeer {
    @synchronized (sharedGeneral) {
        live = NO;
        if (sharedGeneral.board.writer == ownerPid) {
            sharedGeneral.board = nil;
            ++sharedGeneral.changes;
            ++sharedGeneral.state;
        }
    }
}

- (unsigned)slotForName:(NSString *)name create:(BOOL)create {
    if (!name.length || name.length > 256) return boardCount;
    if ([PBGeneralPasteboardName isEqualToString:name]) return general;
    unsigned empty = boardCount;
    for (unsigned i = 1; i < boardCount; ++i) {
        if (!boards[i]) {
            if (create && empty == boardCount) empty = i;
        } else if ([boards[i].collection.name isEqualToString:name]) return i;
    }
    return empty;
}

- (void)pasteboardWithName:(NSString *)name createIfNeeded:(BOOL)create completionBlock:(LookupReply)reply {
    unsigned slot = [self slotForName:name create:create];
    if (slot == boardCount) { reply(nil, PBPasteboardNameNotAvailableError(name, nil)); return; }
    if (slot == general && sharedGeneral) {
        PBItemCollection *collection;
        @synchronized (sharedGeneral) {
            if (live && !sharedGeneral.board && create) {
                IUWPSavedBoard *board = [IUWPSavedBoard new];
                board.collection = [PBItemCollection new];
                board.collection.name = name;
                board.collection.persistent = YES;
                board.collection.changeCount = sharedGeneral.changes;
                if (board.collection) sharedGeneral.board = board;
            }
            collection = live ? sharedGeneral.board.collection : nil;
        }
        reply(collection, collection ? nil : PBPasteboardNameNotAvailableError(name, nil));
        return;
    }
    if (!boards[slot]) {
        IUWPSavedBoard *board = [IUWPSavedBoard new];
        board.collection = [PBItemCollection new];
        board.collection.name = name;
        board.collection.persistent = YES;
        if (board.collection) boards[slot] = board;
    }
    PBItemCollection *collection = boards[slot].collection;
    reply(collection, collection ? nil : PBPasteboardNameNotAvailableError(name, nil));
}

- (void)localGeneralPasteboardCompletionBlock:(LookupReply)reply {
    [self pasteboardWithName:PBGeneralPasteboardName createIfNeeded:YES completionBlock:reply];
}

- (void)savePasteboard:(PBItemCollection *)collection dataProviderEndpoint:(NSXPCListenerEndpoint *)endpoint
       completionBlock:(SaveReply)reply {
    // UIKit may create the collection locally and send a save without a create RPC.
    unsigned slot = [self slotForName:collection.name create:YES];
    NSUInteger items = collection.items.count;
    if (slot == boardCount || !collection.UUID || !collection.persistent || collection.expirationDate ||
        items > 1 || (items && !plainText(collection.items[0]))) {
        reply(nil, PBNotAuthorizedError(nil)); return;
    }
    IUWPSavedBoard *next = [IUWPSavedBoard new];
    if (items) {
        next.provider = connectProvider(endpoint, ownerPid);
        if (!next.provider) { reply(nil, PBNotAuthorizedError(nil)); return; }
    }
    if (slot == general && sharedGeneral) {
        PBSaveResponse *response = nil;
        @synchronized (sharedGeneral) {
            if (live && next) {
                long count = sharedGeneral.changes + 1;
                response = [[PBSaveResponse alloc] initWithNotificationState:sharedGeneral.state + 1
                                                                    changeCount:count sharingToken:nil];
                if (response) {
                    collection.changeCount = count;
                    next.collection = collection;
                    next.writer = items ? ownerPid : 0;
                    sharedGeneral.board = next;
                    sharedGeneral.changes = count;
                    ++sharedGeneral.state;
                }
            }
        }
        reply(response, response ? nil : PBNotAuthorizedError(nil));
        return;
    }
    long count = boards[slot].collection.changeCount + 1;
    PBSaveResponse *response = [[PBSaveResponse alloc] initWithNotificationState:state + 1
                                                                    changeCount:count sharingToken:nil];
    if (!next || !response) { reply(nil, PBPasteboardNameNotAvailableError(collection.name, nil)); return; }
    collection.changeCount = count;
    next.collection = collection;
    boards[slot] = next;
    ++state;
    reply(response, nil);
}

- (void)requestItemFromPasteboardWithName:(NSString *)name UUID:(NSUUID *)uuid
                    authenticationMessage:(BKSHIDEventAuthenticationMessage *)auth itemIndex:(NSUInteger)index
                           typeIdentifier:(NSString *)type dataOwner:(long)owner loadContext:(PBLoadRequestContext *)context
                          completionBlock:(ItemReply)reply {
    (void)auth; (void)owner; (void)context;
    unsigned slot = [self slotForName:name create:NO];
    IUWPSavedBoard *board = slot == boardCount ? nil : boards[slot];
    if (slot == general && sharedGeneral) {
        @synchronized (sharedGeneral) { board = live ? sharedGeneral.board : nil; }
    }
    if (!board.provider || ![board.collection.UUID isEqual:uuid] || index >= board.collection.items.count) {
        reply(nil, nil, nil, PBNotAuthorizedError(nil)); return;
    }
    PBItem *item = board.collection.items[index];
    if (![item.availableTypes containsObject:type]) { reply(nil, nil, nil, PBNotAuthorizedError(nil)); return; }
    NSError *failure = nil;
    NSData *bytes = fetchProviderBytes(board.provider, index, type, &failure);
    if (!bytes && !failure) failure = PBNotAuthorizedError(nil);
    reply(bytes, nil, nil, failure);
}

- (void)deletePersistentPasteboardWithName:(NSString *)name completionBlock:(void (^)(unsigned long long, NSError *))reply {
    unsigned slot = [self slotForName:name create:NO];
    if (slot == general || slot == boardCount) { reply(0, PBNotAuthorizedError(nil)); return; }
    boards[slot] = nil;
    reply(++state, nil);
}

- (void)didPasteContentsFromPasteboardWithName:(NSString *)name UUID:(NSUUID *)uuid completionBlock:(void (^)(void))reply {
    (void)name; (void)uuid; reply();
}
- (void)requestSecurePasteAuthenticationMessageWithContext:(NSUInteger)context forClientVersionedPID:(long)pid
                                           completionBlock:(void (^)(BKSHIDEventAuthenticationMessage *, NSError *))reply {
    (void)context; (void)pid; reply(nil, PBNotAuthorizedError(nil));
}
- (void)getAllPasteboardsCompletionBlock:(void (^)(NSArray *, NSError *))reply {
    reply(nil, PBNotAuthorizedError(nil));
}
- (void)getRemoteContentForLayerContextWithId:(NSUInteger)identifier slotStyle:(UISSlotStyle *)style
                               pasteButtonTag:(PBPasteButtonTag *)tag completionBlock:(void (^)(UISSlotRemoteContent *, NSError *))reply {
    (void)identifier; (void)style; (void)tag; reply(nil, PBNotAuthorizedError(nil));
}
- (void)requestPatternDetectionsFromPasteboardWithName:(NSString *)name UUID:(NSUUID *)uuid
                                 authenticationMessage:(BKSHIDEventAuthenticationMessage *)auth itemIndex:(NSUInteger)index
                                              patterns:(NSSet *)patterns needValues:(BOOL)values dataOwner:(long)owner
                                       completionBlock:(void (^)(NSDictionary *, NSError *))reply {
    (void)name; (void)uuid; (void)auth; (void)index; (void)patterns; (void)values; (void)owner;
    reply(nil, PBNotAuthorizedError(nil));
}
- (void)performJanitorialTasksCompletionBlock:(void (^)(void))reply { reply(); }
@end

#ifdef IUWP_PASTED_WORKER
// Only catalog clients can reach this listener. Keep named boards per
// connection. The ordinary text board still authenticates the writer.
@interface IUWPSharedPasted : NSObject {
    NSXPCConnection *connections[2];
    int identities[2];
}
@property(nonatomic,strong) IUWPSharedGeneral *board;
- (void)removeConnection:(NSXPCConnection *)connection atIndex:(unsigned)slot;
@end

@implementation IUWPSharedPasted
- (void)removeConnection:(NSXPCConnection *)connection atIndex:(unsigned)slot {
    @synchronized (self) {
        if (connections[slot] == connection) {
            connections[slot] = nil;
            identities[slot] = 0;
        }
    }
}

- (BOOL)listener:(NSXPCListener *)sender shouldAcceptNewConnection:(NSXPCConnection *)connection {
    if (sender != listener || !connection || !self.board) return NO;
    int pid = connection.processIdentifier;
    NSXPCInterface *interface = PBNewClientToServerXPCInterface();
    IUWPPasted *client = [IUWPPasted new];
    if (pid <= 1 || !interface || !client) return NO;
    unsigned slot = 2;
    @synchronized (self) {
        for (unsigned i = 0; i < 2; ++i) {
            if (identities[i] == pid) return NO;
            if (!connections[i] && slot == 2) slot = i;
        }
        if (slot == 2) return NO;
        connections[slot] = connection;
        identities[slot] = pid;
    }
    [client useSharedGeneral:self.board owner:pid];
    __weak IUWPSharedPasted *owner = self;
    __weak NSXPCConnection *connected = connection;
    [connection setInvalidationHandler:^{
        [client disconnectSharedPeer];
        [owner removeConnection:connected atIndex:slot];
    }];
    [connection setExportedInterface:interface];
    [connection setExportedObject:client];
    [connection resume];
    return YES;
}
@end

int main(int argc, char **argv) {
    extern int strcmp(const char *, const char *);
    @autoreleasepool {
        static id service;
        if (argc == 2 && !strcmp(argv[1], "--shared-text")) {
            IUWPSharedPasted *shared = [IUWPSharedPasted new];
            shared.board = [IUWPSharedGeneral new];
            if (!shared.board) return 1;
            service = shared;
        } else if (argc == 1) {
            service = [IUWPPasted new];
        } else return 1;
        listener = [[NSXPCListener alloc] initWithMachServiceName:@"org.iuwp.private-pasted"];
        if (!listener || !service) return 1;
        [listener setDelegate:service];
        [listener resume];
        NSRunLoop *loop = [NSRunLoop currentRunLoop];
        if (!loop) return 1;
        for (;;) {
            @autoreleasepool { [loop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1]]; }
        }
    }
}
#else
static int startListener(void) {
    @autoreleasepool {
        static IUWPPasted *service;
        if (listener) return pastedLookup() == 0;
        if (pastedLookup() != 1102) return 0;
        service = [IUWPPasted new];
        listener = [[NSXPCListener alloc] initWithMachServiceName:@"com.apple.pasteboard.pasted"];
        [listener setDelegate:service];
        [listener resume];
        // The framework caches a failed first lookup. Allow asynchronous
        // check-in to complete before the app asks for its first board.
        int kr;
        NSDate *end = [NSDate dateWithTimeIntervalSinceNow:1];
        while ((kr = pastedLookup()) == 1102 && end.timeIntervalSinceNow > 0) {
            [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
        }
        if (!kr) return 1;
        [listener invalidate];
        listener = nil;
        service = nil;
        return 0;
    }
}

// dyld only loads this library for explicit local pasteboard launches.
__attribute__((constructor))
static void startPasteboard(void) {
    if (!startListener()) {
        extern long write(int, const void *, unsigned long);
        static const char message[] = "iUWP: local pasteboard startup failed\n";
        write(2, message, sizeof message - 1);
    }
}
#endif
