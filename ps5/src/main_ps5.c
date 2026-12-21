/* Native PS5 entry for NFS Underground. MIT. */
#include "platform/win32_compat.h"
#include "sha256.h"
#include "game_revision.h"
#include "xbe_check.h"
#include "disc_image.h"
#include "ui_text.h"
#include "screen_ps5.h"
#include "hd_textures.h"
#include <SDL3/SDL.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <strings.h>
extern int nfsu1_game_main(int,char **);
extern int g_crash_log_fd; /* upstream/src/main.c crash_signal writes here past the pipe */
/* Native TLS check: the value is .tdata's init image (0x37f), placed by the loader at the offset lld assumed. */
extern __thread uint16_t g_fp_control_word;
static void *tls_probe(void *out) { *(unsigned *)out=g_fp_control_word;return NULL; }
extern int sceSystemServiceHideSplashScreen(void);
extern int sceKernelDebugOutText(int,const char *);
extern int scePthreadSetaffinity(unsigned long,unsigned long);
extern int sceKernelSendNotificationRequest(int,void *,size_t,int);
extern int sceKernelUsleep(unsigned);
extern int nfsu1_movie_skip_down(void);
extern void nfsu1_ps5_video_hz_start(void);   /* video_hz.c */
extern void nfsu1_prof_start(void);           /* prof_ps5.c: RECOMP_PROF */
static void notify(const char *text) {
 struct { char reserved[45];char message[3075]; } note;memset(&note,0,sizeof note);
 snprintf(note.message,sizeof note.message,"reUndr: %s",text);sceKernelSendNotificationRequest(0,&note,sizeof note,0);
}
static void *game(void *unused) { (void)unused;return (void *)(intptr_t)nfsu1_game_main(0,NULL); }
/* Any default.xbe is run; the log says whether it is the build the port was made from. */
static void log_xbe(const char *path) {
 static const Nfsu1XbeSection ref[]=NFSU1_XBE_SECTIONS;char sha[65];
 int known=nfsu1_xbe_check(path,NFSU1_XBE_SHA256,ref,sizeof ref/sizeof *ref,sha);
 fprintf(stderr,"[XBE] %s SHA-256 %s: %s\n",path,sha[0]?sha:"unreadable",known?"supported NTSC-U build":"other build, may not work");
}
static int valid(const char *dir) {
 char path[1024];struct stat st;
 snprintf(path,sizeof path,"%s/default.xbe",dir);
 if(stat(path,&st)||!S_ISREG(st.st_mode))return 0;
 const char *parts[]={"CARS","TRACKS","FRONTEND","GLOBAL","SOUND","MOVIES","LANGUAGES","MEMCARD"};
 for(unsigned i=0;i<sizeof parts/sizeof *parts;i++) { snprintf(path,sizeof path,"%s/%s",dir,parts[i]); if(stat(path,&st)||!S_ISDIR(st.st_mode))return 0; }
 return 1;
}
static void remove_tree(const char *path) {
 DIR *d=opendir(path);
 if(!d) { unlink(path);return; }
 for(struct dirent *e;(e=readdir(d));) {
  if(!strcmp(e->d_name,".")||!strcmp(e->d_name,".."))continue;
  char child[1024];snprintf(child,sizeof child,"%s/%s",path,e->d_name);remove_tree(child);
 }
 closedir(d);rmdir(path);
}
#define ACCENT 0xff8ed6f0
static const Nfsu1ScreenLine UNPACKING[]={
 {260,7,ACCENT,"Unpacking your disc image"},
 {380,4,0,"This happens once. The game needs about 1.6 GB on the console."},
 {440,4,0,"When it is done, the game starts and you can delete the .iso."}};
static void unpack_progress(unsigned percent) {
 nfsu1_screen_show(UNPACKING,sizeof UNPACKING/sizeof *UNPACKING,(int)percent);
}
static const Nfsu1ScreenLine PREPARING_HD[]={
 {260,7,ACCENT,"Opening the HD textures"},
 {380,4,0,"This happens once for a new HD patch: your game files are its key."},
 {440,4,0,"Then the game starts, with every HD texture ready."}};
static void hd_progress(unsigned percent) {
 nfsu1_screen_show(PREPARING_HD,sizeof PREPARING_HD/sizeof *PREPARING_HD,(int)percent);
}
/* Not enough room for the HD patch: say so, then play without it. */
static void no_hd_room(uint32_t mb) {
 char need[96];snprintf(need,sizeof need,"The HD patch needs %u MB free on the disk that holds it.",(unsigned)mb);
 const Nfsu1ScreenLine lines[]={
  {260,7,ACCENT,"Not enough free space"},
  {380,4,0,need},
  {440,4,0,"Old packs stay in hd.bak-... folders: delete them to make room."},
  {860,4,0,"Press Cross to start the game with the textures it has."}};
 if(nfsu1_screen_show(lines,sizeof lines/sizeof *lines,-1))return;
 for(int i=0;i<300&&!nfsu1_movie_skip_down();i++)sceKernelUsleep(50000);   /* 15 s, then the game starts anyway */
}
static int image_error;
/* 0 when dir holds no image of the supported disc, 1 once it is unpacked. */
static int unpack_image_in(const char *dir,const char *target) {
 DIR *d=opendir(dir);
 if(!d)return 0;
 char part[1024],image[1024];int unpacked=0;
 snprintf(part,sizeof part,"%s.part",target);
 for(struct dirent *e;!unpacked&&(e=readdir(d));) {
  size_t length=strlen(e->d_name);
  if(length<5||strcasecmp(e->d_name+length-4,".iso")||e->d_name[0]=='.')continue;
  snprintf(image,sizeof image,"%s/%s",dir,e->d_name);
  remove_tree(part);
  int result=nfsu1_image_extract(image,part,NULL,unpack_progress);
  if(result==NFSU1_IMAGE_OK) {
   if(rename(part,target))result=NFSU1_IMAGE_WRITE;
   else unpacked=1;
  }
  if(result==NFSU1_IMAGE_DAMAGED||result==NFSU1_IMAGE_WRITE)image_error=result;
  fprintf(stderr,"[IMAGE] %s: %d\n",image,result);
 }
 closedir(d);remove_tree(part);
 return unpacked;
}
static int unpack_image(const char *target) {
 char dir[64];
 if(unpack_image_in("/data/reUndr",target))return 1;
 for(int i=0;i<8;i++) {
  snprintf(dir,sizeof dir,"/mnt/usb%d/reUndr",i);if(unpack_image_in(dir,target))return 1;
  snprintf(dir,sizeof dir,"/mnt/usb%d",i);if(unpack_image_in(dir,target))return 1;
 }
 return 0;
}
/* Says what is wrong and where things go, then waits for Cross. */
__attribute__((noreturn)) static void no_game(void) {
 static const Nfsu1ScreenLine damaged[]={
  {260,7,ACCENT,"The disc image is damaged"},
  {380,4,0,"Make it again from your disc, or copy it to the console again."},
  {860,4,0,"Press Cross to close."}};
 static const Nfsu1ScreenLine no_room[]={
  {260,7,ACCENT,"Not enough free space"},
  {380,4,0,"The game needs about 1.6 GB free on the console."},
  {860,4,0,"Press Cross to close."}};
 static const Nfsu1ScreenLine missing[]={
  {260,7,ACCENT,"Game not found"},
  {380,4,0,"reUndr runs your own copy of the original Xbox game."},
  {450,4,0,"Copy your disc image (.iso) to one of these places:"},
  {520,4,ACCENT,"/data/reUndr/"},
  {570,4,ACCENT,"/mnt/usb0/reUndr/  or  /mnt/usb0/   (usb0 to usb7)"},
  {650,4,0,"Or copy the unpacked disc to this folder:"},
  {700,4,ACCENT,"/data/reUndr/game/"},
  {860,4,0,"Then start reUndr again. Press Cross to close."}};
 const Nfsu1ScreenLine *lines=missing;unsigned count=sizeof missing/sizeof *missing;
 const char *note="game files not found. Copy your disc image (.iso) to /data/reUndr. See README.txt.";
 if(image_error==NFSU1_IMAGE_DAMAGED) { lines=damaged;count=sizeof damaged/sizeof *damaged;note="the disc image is damaged. See README.txt."; }
 else if(image_error==NFSU1_IMAGE_WRITE) { lines=no_room;count=sizeof no_room/sizeof *no_room;note="no room for the game: it needs 1.6 GB. See README.txt."; }
 notify(note);
 sceKernelDebugOutText(0,"[NFSU1] Missing game. Expected /app0/game or /data/reUndr/game\n");
 fprintf(stderr,"Missing Xbox disc: no default.xbe with the game folders\n");fflush(stderr);
 if(nfsu1_screen_show(lines,count,-1)==0) {
  while(!nfsu1_movie_skip_down())sceKernelUsleep(50000);
 }
 else sceKernelUsleep(200000);
 _exit(0);
}
struct log_sink { int from,to; };
static void *log_writer(void *arg) {
 struct log_sink *s=arg; char buf[16384];
 for(;;) { ssize_t n=read(s->from,buf,sizeof buf);if(n<0&&errno==EINTR)continue;if(n<=0)break;
   for(ssize_t done=0;done<n;) { ssize_t w=write(s->to,buf+done,n-done);if(w<0&&errno==EINTR)continue;if(w<=0)break;done+=w; }
 }
 close(s->from);close(s->to);return NULL;
}
static FILE *open_log(const char *path,int *fd_out) {
 static struct log_sink sinks[2];static unsigned used;
 int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0666),ends[2];if(fd<0)return NULL;
 if(fd_out)*fd_out=fd;
 if(used<2&&pipe(ends)==0) {
   FILE *stream=fdopen(ends[1],"w");pthread_t th;
   struct log_sink *sink=&sinks[used];*sink=(struct log_sink){ends[0],fd};
   if(stream&&pthread_create(&th,NULL,log_writer,sink)==0) { used++;pthread_detach(th);setvbuf(stream,NULL,_IOLBF,0);return stream; }
   if(stream)fclose(stream);else close(ends[1]);close(ends[0]);
 }
 return fdopen(fd,"w");
}
static void load_settings(void) {
 FILE *f=fopen("/data/reUndr/nfsu1_env.txt","r");if(!f)return;
 char line[4096];
 while(fgets(line,sizeof line,f)) { char *key=line;while(*key==' '||*key=='\t')key++;
   if(*key=='#'||*key=='\n')continue;char *eq=strchr(key,'=');if(!eq)continue;*eq++=0;
   char *end=key+strlen(key);while(end>key&&(end[-1]==' '||end[-1]=='\t'))*--end=0;
   while(*eq==' '||*eq=='\t')eq++;eq[strcspn(eq,"\r\n")]=0;if(*key)setenv(key,eq,1);
 }fclose(f);
}
/* 01.001.000 kept the disc in /data/nfsu1 and the rest in /data/nfsu1/PPSA99025.
   Moves what is not in /data/reUndr yet, then drops the old logs and empty folders. */
static void move_old_data(void) {
 static const char *const kept[]={"save","ui","nfsu1_env.txt","nfsu1x_options.txt",
  "vkspirv.bin","progcache.bin","vkpipes.bin","vkpipecache.bin"};
 char from[512],to[512];struct stat st;
 for(unsigned i=0;i<sizeof kept/sizeof *kept;i++) {
  snprintf(from,sizeof from,"/data/nfsu1/PPSA99025/%s",kept[i]);snprintf(to,sizeof to,"/data/reUndr/%s",kept[i]);
  if(stat(to,&st))rename(from,to);
 }
 unlink("/data/nfsu1/PPSA99025/stdout.log");unlink("/data/nfsu1/PPSA99025/stderr.log");
 rmdir("/data/nfsu1/PPSA99025");
 DIR *d=opendir("/data/nfsu1");
 if(!d)return;
 for(struct dirent *e;(e=readdir(d));) {
  size_t length=strlen(e->d_name);
  if(e->d_name[0]=='.'||(strcmp(e->d_name,"game")&&strcmp(e->d_name,"hd")
    &&(length<5||strcasecmp(e->d_name+length-4,".iso"))))continue;
  snprintf(from,sizeof from,"/data/nfsu1/%s",e->d_name);snprintf(to,sizeof to,"/data/reUndr/%s",e->d_name);
  if(stat(to,&st))rename(from,to);
 }
 closedir(d);rmdir("/data/nfsu1");
}
/* Files under /data/reUndr stay writable for everyone: PS5Upload and FTP run as another user
   and could not replace saves the game had written 644 in 755 folders. The runtime opens up
   saves as it makes them (chmod: umask() is an illegal call for the title, 0xa002030a on the
   console 2026-11-26); this opens up those made before. Top-level files, and save/ in full. */
static void open_up(const char *dir,int depth) {
 DIR *d=opendir(dir);struct dirent *e;char p[1024];struct stat st;if(!d)return;
 while((e=readdir(d))) {
   if(e->d_name[0]=='.')continue;snprintf(p,sizeof p,"%s/%s",dir,e->d_name);if(stat(p,&st))continue;
   if(S_ISDIR(st.st_mode)) { if(depth>0) { if((st.st_mode&0777)!=0777)chmod(p,0777);open_up(p,depth-1); } }
   else if(S_ISREG(st.st_mode)&&(st.st_mode&0666)!=0666)chmod(p,(st.st_mode&0777)|0666);
 }
 closedir(d);
}
int main(int argc,char **argv) {
 (void)argc;(void)argv;
 scePthreadSetaffinity((unsigned long)pthread_self(),0x1fff);
 mkdir("/data/reUndr",0777);chmod("/data/reUndr",0777);
 move_old_data();
 mkdir("/data/reUndr/save",0777);chmod("/data/reUndr/save",0777);
 open_up("/data/reUndr",0);open_up("/data/reUndr/save",8);
 FILE *out=open_log("/data/reUndr/stdout.log",NULL),*err=open_log("/data/reUndr/stderr.log",&g_crash_log_fd);
 if(!out||!err)return 1;stdout=out;stderr=err;load_settings();
 sceKernelDebugOutText(0,"[NFSU1] PS5 native boot 01.003.000\n");
 SDL_SetHint(SDL_HINT_VIDEO_DRIVER,"offscreen");
 setenv("RECOMP_GIL_EAGER","1",0);setenv("RECOMP_CULL","0",0);
 setenv("RECOMP_GL_SCALE","4.5",0);setenv("RECOMP_VK_HEADLESS","0",1);
 /* Lossless HD UI shares the existing LRU with world textures. */
 setenv("RECOMP_GL_TEX_MB","512",0);
 /* 120 fps where the output takes 119.88 Hz (video_hz.c), 60 elsewhere. */
 setenv("RECOMP_QUIET","1",0);setenv("NFSU2_FPS_CAP","120",0);
 /* Vulkan commands recorded on a thread of their own, beside the pushbuffer
    executor (docs/PERFORMANCE.md). RECOMP_VK_THREAD=0 records on the executor. */
 setenv("RECOMP_VK_THREAD","1",0);
 /* Guest clocks from the TSC: clock_gettime is a ~20 us system call on the PS5 (PS5_Vulkan docs/HARDWARE_FINDINGS.md:3261-3266). Measured on a PS5 (Inner City race): guest main thread 6.75->5.65 ms/frame, race hitches 2->0. RECOMP_FAST_TIME=0 in nfsu1_env.txt restores clock_gettime. */
 setenv("RECOMP_FAST_TIME","1",0);
 { unsigned other=0;pthread_t t;if(!pthread_create(&t,NULL,tls_probe,&other))pthread_join(t,NULL);
   fprintf(stderr,"[TLS] native: main fp_cw=0x%x thread fp_cw=0x%x (want 0x37f)\n",g_fp_control_word,other);fflush(stderr); }
 char dir[1024]="/app0/game";
 if(!valid(dir))snprintf(dir,sizeof dir,"/data/reUndr/game");
 if(!valid(dir)) {
   int found=0;
   for(int i=0;i<8&&!found;i++) { snprintf(dir,sizeof dir,"/mnt/usb%d/reUndr/game",i);found=valid(dir); }
   if(!found&&unpack_image("/data/reUndr/game")) { snprintf(dir,sizeof dir,"/data/reUndr/game");found=valid(dir); }
   if(!found)no_game();
   nfsu1_screen_close();
 }
 { char xbe[1100];snprintf(xbe,sizeof xbe,"%s/default.xbe",dir);log_xbe(xbe); }
 setenv("NFSU2_GAME_DIR",dir,1);
 /* A disc built into the app already has its text changed. */
 if(strcmp(dir,"/app0/game")) { mkdir("/data/reUndr/ui",0777);nfsu1_ui_text_prepare(dir,"/data/reUndr/ui"); }
 /* HD packs sit beside the game: /data/reUndr/hd, /mnt/usbN/reUndr/hd. */
 char hd[1024];snprintf(hd,sizeof hd,"%.*shd",(int)strlen(dir)-4,dir);setenv("NFSU1_HD_DIR",hd,0);
 uint32_t hd_mb=nfsu1_hd_patch_prepare(dir,hd_progress);if(hd_mb)no_hd_room(hd_mb);
 nfsu1_screen_close();
 sceSystemServiceHideSplashScreen();
 nfsu1_ps5_video_hz_start();
 nfsu1_prof_start();
 pthread_attr_t attr;pthread_t th;void *rc=NULL;
 pthread_attr_init(&attr);pthread_attr_setstacksize(&attr,16*1024*1024);
 int thread_error=pthread_create(&th,&attr,game,NULL);pthread_attr_destroy(&attr);
 if(thread_error)return 1;
 pthread_join(th,&rc);return (int)(intptr_t)rc;
}
