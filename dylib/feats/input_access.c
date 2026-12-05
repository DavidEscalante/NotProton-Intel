#include "input_access.h"
#include "../util/log.h"

#include <CoreGraphics/CoreGraphics.h>
#include <stdlib.h>

// Steam needs this permission for Steam Input. Re-signing Steam silently breaks the existing approval.
void np_input_access_check(void) {
    if (CGPreflightPostEventAccess()) {
        NP_LOG("input access: granted");
        setenv("NOTPROTON_INPUT_ACCESS", "1", 1);
        return;
    }
    NP_LOG("input access: missing, asking macOS");
    setenv("NOTPROTON_INPUT_ACCESS", "0", 1);  // for the Intel run script
    CGRequestPostEventAccess();
}
