// Left stick read straight from libScePad (scePadGetHandle + scePadReadState): on the console the
// axis value SDL reports could stay at the last pushed position after the stick was released.
#include "pad_direct.hpp"
#include "log.hpp"

#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include <string.h>

bool PadDirectLeftStick(int *x, int *y)
{
    static int handle = -1;
    static int tries = 0;
    if (handle < 0)
    {
        if (tries >= 5)
            return false;
        tries++;
        int32_t user = -1;
        sceUserServiceGetInitialUser(&user);
        handle = scePadGetHandle(user, 0 /* standard */, 0);
        LogFmt(LOG_INFO, "Pad direct: scePadGetHandle(user %d) = %d", user, handle);
        if (handle < 0)
            return false;
    }
    OrbisPadData data;
    memset(&data, 0, sizeof(data));
    if (scePadReadState(handle, &data) != 0 || !data.connected)
        return false;
    // 0..255 with the centre at 128 -> SDL's range.
    *x = ((int)data.leftStick.x - 128) * 256;
    *y = ((int)data.leftStick.y - 128) * 256;
    return true;
}
