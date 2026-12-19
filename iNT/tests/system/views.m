// An application-owned UIKit view tree, rendered once without a scene manager.
#include "pattern.h"

extern int BKSDisplayServicesGetMainScreenInfo(float *, float *, float *, float *);
extern int iuwp_present_view(void *, double);

int main(void) {
    @autoreleasepool {
        float width = 0, height = 0, scale = 0, rotation = 0;
        if (BKSDisplayServicesGetMainScreenInfo(&width, &height, &scale, &rotation)) return 1;
        CGRect bounds = {0, 0, width, height};
        UIView *canvas = [[UIView alloc] initWithFrame:bounds];
        if (!canvas) return 2;
        pattern(canvas, bounds, 0);
        int status = iuwp_present_view(canvas, scale);
        [canvas release];
        return status ? 3 : 0;
    }
}
