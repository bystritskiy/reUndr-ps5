/* Behavioral tests for two physical users, hotplug and per-port rumble. */
#include "pad_ps5.h"
#include "platform/win32_compat.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
typedef struct { int user[4]; } LoginUsers;
static int users[4] = {10,20,-1,-1}, initial=10, list_error;
static int live[4], borrowed[4], opened[4], closes[4], read_error[4];
static unsigned buttons[4], filter_calls[2];
static uint8_t motors[4][2];
static int initialized, pad_initialized, list_calls;
static time_t ticks = 1;
static long tick_ms;
static int index_of(int user) { assert(user>=10 && user<=40 && user%10==0);return user/10-1; }
int clock_gettime(clockid_t id, struct timespec *out)
{ assert(id==CLOCK_MONOTONIC);*out=(struct timespec){.tv_sec=ticks,.tv_nsec=tick_ms*1000000L};return 0; }
int sceUserServiceInitialize(const void *p) { assert(!p);initialized++;return 0; }
int scePadInit(void) { pad_initialized++;return 0; }
int sceUserServiceGetInitialUser(int *out) { *out=initial;return initial<0?-1:0; }
int sceUserServiceGetLoginUserIdList(LoginUsers *out)
{ list_calls++;if(list_error)return -1;memcpy(out->user,users,sizeof users);return 0; }
int scePadOpen(int user, int type, int index, const void *p)
{
    assert(!type&&!index&&!p);
    int i=index_of(user);if(borrowed[i])return -1;
    assert(!opened[i]);opened[i]=1;return 100+i;
}
int scePadGetHandle(int user, int type, int index)
{ assert(!type&&!index);int i=index_of(user);return borrowed[i]?100+i:-1; }
int scePadClose(int handle)
{ int i=handle-100;assert(i>=0&&i<4&&!borrowed[i]&&opened[i]);opened[i]=0;closes[i]++;return 0; }
int scePadSetVibrationMode(int handle, int mode)
{ assert(handle>=100&&handle<104&&mode==2);return 0; }
int scePadReadState(int handle, void *out)
{
    int i=handle-100;assert(i>=0&&i<4&&(opened[i]||borrowed[i]));
    if(read_error[i])return -1;
    Nfsu1PadData *p=out;memset(p,0,sizeof(*p));p->connected=live[i];
    p->lx=p->ly=p->rx=p->ry=128;p->buttons=buttons[i];return 0;
}
int scePadSetVibration(int handle, const void *data)
{ int i=handle-100;assert(i>=0&&i<4);memcpy(motors[i],data,2);return 0; }
/* gear_pulse_ps5.c: no race here. */
static uint8_t gear_motors[2][2];
void nfsu1_gear_pulse_motors(unsigned port, uint8_t large, uint8_t small)
{ assert(port<2);gear_motors[port][0]=large;gear_motors[port][1]=small; }
void nfsu1_gear_pulse_update(unsigned port, int handle, int menu_open) { (void)port;(void)handle;(void)menu_open; }
/* triggers_ps5.c: both triggers off while the handle is still open. */
static int trig_released[4];
void nfsu1_triggers_update(unsigned port, int handle, int connected, int menu_open, uint8_t r2)
{ (void)port;(void)handle;(void)connected;(void)menu_open;(void)r2; }
void nfsu1_triggers_release(unsigned port, int handle)
{ int i=handle-100;assert(port<2&&i>=0&&i<4&&(opened[i]||borrowed[i]));trig_released[i]++; }
void nfsu1_triggers_report(void) {}
/* haptics_ps5.c: each pad's user at connect and disconnect; while `haptics` is set the motors get 0. */
static int bound[2]={-2,-2}, haptics;
void nfsu1_haptics_bind(unsigned port, int user) { assert(port<2);bound[port]=user; }
int nfsu1_haptics_motors(unsigned port, unsigned large, unsigned small, const uint8_t legacy[2])
{ assert(port<2&&legacy);(void)large;(void)small;return haptics; }
static int haptics_menu;
void nfsu1_haptics_update(unsigned port, int handle, int menu_open) { (void)handle;if(port==0)haptics_menu=menu_open; }
static int reports;
void nfsu1_haptics_report(void) { reports++; }
/* car_state_ps5.c: no race here either. */
void nfsu1_car_state_poll(int menu_open) { (void)menu_open; }
static void filter(void *state, unsigned port)
{ assert(state&&port<2);filter_calls[port]++; }
extern void xbox_InputSetHostFilter(void (*)(void *,unsigned));
static XBOX_INPUT_STATE get(unsigned port, int connected)
{
    XBOX_INPUT_STATE s;memset(&s,0xcc,sizeof s);
    assert(xbox_InputGetState(port,&s)==(connected?ERROR_SUCCESS:ERROR_DEVICE_NOT_CONNECTED));
    if(!connected){XBOX_INPUT_STATE zero={0};assert(!memcmp(&s,&zero,sizeof s));}
    return s;
}
/* Runs after input_ps5.c's own exit handler (registered later): nothing reopens. */
static void after_exit(void)
{
    live[0]=live[1]=1;ticks++;get(0,0);get(1,0);
    assert(!opened[0]&&!opened[1]&&!opened[2]&&!opened[3]);
    puts("Input after exit: pads stay closed: pass");
}
int main(void)
{
    atexit(after_exit);
    live[0]=live[1]=1;buttons[0]=0x4000;buttons[1]=0x2000;
    xbox_InputSetHostFilter(filter);
    XBOX_INPUT_STATE p1=get(0,1),p2=get(1,1);
    assert(p1.Gamepad.bAnalogButtons[XBOX_BUTTON_A]==255 && !p1.Gamepad.bAnalogButtons[XBOX_BUTTON_B]);
    assert(p2.Gamepad.bAnalogButtons[XBOX_BUTTON_B]==255 && !p2.Gamepad.bAnalogButtons[XBOX_BUTTON_A]);
    assert(p1.dwPacketNumber==1 && p2.dwPacketNumber==1);
    assert(filter_calls[0]==1&&filter_calls[1]==1);
    assert(bound[0]==10&&bound[1]==20);
    get(2,0);get(0xffffffff,0);assert(xbox_InputGetState(0,NULL)==ERROR_DEVICE_NOT_CONNECTED);
    int scans=list_calls;for(int n=0;n<20;n++)get(0,1);assert(scans==list_calls);
    XBOX_VIBRATION v1={.wLeftMotorSpeed=0xabcd,.wRightMotorSpeed=0x1234};
    XBOX_VIBRATION v2={.wLeftMotorSpeed=0x4567,.wRightMotorSpeed=0x89ab};
    assert(!xbox_InputSetState(0,&v1)&&!xbox_InputSetState(1,&v2));
    /* The right grip follows the large motor unless the small one is stronger. */
    assert(motors[0][0]==0xab&&motors[0][1]==0xab&&motors[1][0]==0x45&&motors[1][1]==0x89);
    /* While haptics play pad 1's rumble, its motors stay still; pad 2 keeps its own. */
    haptics=1;assert(!xbox_InputSetState(0,&v1)&&!motors[0][0]&&!motors[0][1]);haptics=0;
    assert(gear_motors[0][0]==0xab);    /* the gear knock keeps the title's bytes, not the zeroed ones */
    {int r=reports;get(0,1);assert(reports==r+1);get(1,1);assert(reports==r+1);}   /* pad 1 polls report */
    assert(!xbox_InputSetState(0,&v1)&&motors[0][0]==0xab);
    assert(xbox_InputSetState(2,&v1)==ERROR_DEVICE_NOT_CONNECTED);
    XBOX_INPUT_CAPABILITIES caps;assert(!xbox_InputGetCapabilities(1,0,&caps)&&caps.Type==1);
    /* Port menu. Options or Touchpad alone reaches the title 100 ms late and a
     * shorter tap is still seen; the two together never do, until both are up. */
    const unsigned menu_keys=XBOX_GAMEPAD_START|XBOX_GAMEPAD_BACK;
    buttons[0]=0x08;assert(!(get(0,1).Gamepad.wButtons&menu_keys));
    tick_ms+=100;assert(get(0,1).Gamepad.wButtons&XBOX_GAMEPAD_START);
    buttons[0]=0;assert(!(get(0,1).Gamepad.wButtons&menu_keys));
    buttons[0]=0x100008;assert(!(get(0,1).Gamepad.wButtons&menu_keys));
    tick_ms+=200;assert(!(get(0,1).Gamepad.wButtons&menu_keys));
    buttons[0]=0x08;tick_ms+=200;assert(!(get(0,1).Gamepad.wButtons&menu_keys));
    buttons[0]=0;get(0,1);
    buttons[0]=0x100000;get(0,1);tick_ms+=30;buttons[0]=0;
    assert(get(0,1).Gamepad.wButtons&XBOX_GAMEPAD_BACK);
    tick_ms+=60;assert(!(get(0,1).Gamepad.wButtons&menu_keys));
    /* While the menu holds pad 1, and until its buttons are let go, the title
     * sees none of them; the menu reads them raw. Pad 2 is not held. */
    buttons[0]=0x4000;nfsu1_ps5_pad_hold(1);
    /* The held title may stop reading its pads: the menu's own read silences the haptics. */
    nfsu1_ps5_pad_buttons();assert(haptics_menu);
    assert(!get(0,1).Gamepad.bAnalogButtons[XBOX_BUTTON_A]&&nfsu1_ps5_pad_buttons()==0x4000);
    assert(get(1,1).Gamepad.bAnalogButtons[XBOX_BUTTON_B]==255);
    nfsu1_ps5_pad_hold(0);assert(!get(0,1).Gamepad.bAnalogButtons[XBOX_BUTTON_A]);
    buttons[0]=0;get(0,1);
    buttons[0]=0x4000;assert(get(0,1).Gamepad.bAnalogButtons[XBOX_BUTTON_A]==255);
    /* Reordering the system list cannot swap player numbers. */
    users[0]=20;users[1]=10;ticks++;p2=get(1,1);assert(p2.Gamepad.bAnalogButtons[XBOX_BUTTON_B]);
    live[0]=0;get(0,0);get(1,1);live[0]=1;get(0,1);
    /* Mid-game disconnect/reconnect, with no stale state or rumble. */
    live[1]=0;get(1,0);assert(xbox_InputSetState(1,&v2)==ERROR_DEVICE_NOT_CONNECTED);
    assert(bound[1]==-1);
    live[1]=1;assert(get(1,1).dwPacketNumber>p2.dwPacketNumber);
    read_error[1]=1;get(1,0);assert(closes[1]==1&&trig_released[1]==1&&!motors[1][0]&&!motors[1][1]);
    read_error[1]=0;ticks++;get(1,1);
    /* A transient UserService failure preserves both players. */
    list_error=1;ticks++;get(0,1);get(1,1);list_error=0;
    /* Logout evicts the old user. Skip a logged-in user without a pad,
     * and pick the next connected user (including borrowed handle cleanup). */
    users[0]=10;users[1]=30;users[2]=40;users[3]=-1;
    live[2]=0;live[3]=1;buttons[3]=0x8000;borrowed[3]=1;ticks++;
    p2=get(1,1);assert(p2.Gamepad.bAnalogButtons[XBOX_BUTTON_X]==255);
    assert(!opened[1]&&!opened[2]);
    assert(!xbox_InputSetState(1,&v2)&&motors[3][0]==0x45);
    /* No newly assigned pad can take a still-logged-in player's slot 0. */
    live[0]=0;ticks++;get(0,0);get(1,1);live[0]=1;
    nfsu1_ps5_input_shutdown();
    assert(!opened[0]&&!opened[1]&&!opened[2]&&!opened[3]);
    assert(closes[3]==0&&!motors[3][0]&&!motors[3][1]);
    /* Initial-user fallback if enumeration is temporarily unavailable. */
    list_error=1;get(0,1);get(1,0);list_error=0;
    users[1]=20;users[2]=-1;live[1]=1;ticks++;get(1,1);
    assert(initialized==1&&pad_initialized==1);
    nfsu1_ps5_input_shutdown();
    puts("Two-user DualSense input: independent buttons/rumble, stable slots, hotplug, logout, failures, ownership and the port menu combo: pass");
}
