#import "PastedAPI.h"

NSXPCConnection *connectProvider(NSXPCListenerEndpoint *endpoint, int owner);
NSData *fetchProviderBytes(NSXPCConnection *provider, NSUInteger index, NSString *type,
                           NSError * __strong *errorOut);
int pastedLookup(void);
