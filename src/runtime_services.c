/* System services for an offline, single-user console:
 *   - one local user (id 1) who is logged in but not signed in to PSN;
 *   - network cable unplugged: NetCtl disconnected, sockets unavailable;
 *   - common dialogs complete immediately (no UI is drawn yet);
 *   - the whole package is installed (PlayGo reports every chunk local).
 * Every entry here is an explicit contract; unknown functions still stop. */
#define _GNU_SOURCE
#include "runtime.h"
#include "gpu/spartanportgpu.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif
#include "atomic_file.h"

#define USER_ID 1
#define USER_NAME "Player"
#define ORBIS_OK 0
#define USER_INVALID_ARGUMENT ((int32_t)0x80960005)
#define USER_NO_EVENT ((int32_t)0x80960007)
#define SYSTEM_NO_EVENT ((int32_t)0x80A10004)
#define SYSTEM_PARAMETER ((int32_t)0x80A10003)
#define NET_CTL_NOT_CONNECTED ((int32_t)0x80412108)
#define NET_CTL_INVALID_ADDR ((int32_t)0x80412107)
#define NP_SIGNED_OUT ((int32_t)0x80550006)
#define NP_INVALID_ARGUMENT ((int32_t)0x80550003)
#define NET_ENETUNREACH ((int32_t)0x80410133)
#define NET_EINVAL ((int32_t)0x80410116)
#define HTTP_NETWORK ((int32_t)0x80431063)
#define DIALOG_NOT_INITIALIZED ((int32_t)0x80B80003)
#define PLAYGO_BAD_HANDLE ((int32_t)0x80B20009)
#define PLAYGO_BAD_POINTER ((int32_t)0x80B2000A)
#define PLAYGO_BAD_SIZE ((int32_t)0x80B2000B)
#define PLAYGO_BAD_CHUNK ((int32_t)0x80B2000C)
#define AUDIO_IN_NOT_OPENED ((int32_t)0x80260109)
#define TROPHY_INVALID ((int32_t)0x80551604)

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int next_id=1;
static int new_id(void) { pthread_mutex_lock(&lock); int id=next_id++; pthread_mutex_unlock(&lock); return id; }
static void note(const char *what) { printf("Runtime: %s\n",what); }

/* ---- UserService ---- */
static int login_event_pending=1;
static ABI int32_t user_initialize(const void *params) { (void)params; note("UserService initialized (user 1 logged in)"); return 0; }
static ABI int32_t user_terminate(void) { return 0; }
static ABI int32_t user_initial(int32_t *id) { if (!id) return USER_INVALID_ARGUMENT; *id=USER_ID; return 0; }
static ABI int32_t user_list(int32_t *ids) {
    if (!ids) return USER_INVALID_ARGUMENT;
    ids[0]=USER_ID; ids[1]=ids[2]=ids[3]=-1; return 0;
}
static ABI int32_t user_name(int32_t id,char *name,uint64_t size) {
    if (id!=USER_ID || !name) return USER_INVALID_ARGUMENT;
    if (sizeof USER_NAME>size) return (int32_t)0x8096000a; /* BUFFER_TOO_SHORT */
    strcpy(name,USER_NAME); return 0;
}
static ABI int32_t user_event(int32_t *event) {
    if (!event) return USER_INVALID_ARGUMENT;
    pthread_mutex_lock(&lock);
    int pending=login_event_pending; login_event_pending=0;
    pthread_mutex_unlock(&lock);
    if (!pending) return USER_NO_EVENT;
    event[0]=0; event[1]=USER_ID; /* LOGIN */
    return 0;
}

/* ---- SystemService ---- */
static int language(void) { const char *v=getenv("SPARTAN_LANGUAGE"); return v ? atoi(v) : 1; }
static int menu_confirm_is_swapped(const char *s) {
    if (!s) return 0;
    while (*s==' ' || *s=='\t') s++;
    if (!strcmp(s,"1")) return 1;
#ifdef _WIN32
    return !_stricmp(s,"circle") || !_stricmp(s,"swapped") || !_stricmp(s,"true") || !_stricmp(s,"yes") || !_stricmp(s,"on");
#else
    return !strcasecmp(s,"circle") || !strcasecmp(s,"swapped") || !strcasecmp(s,"true") || !strcasecmp(s,"yes") || !strcasecmp(s,"on");
#endif
}
static ABI int32_t system_param(int32_t id,int32_t *value) {
    if (!value) return SYSTEM_PARAMETER;
    switch (id) {
    case 1: *value=language(); break;           /* language (1 = English US, 8 = Russian) */
    case 2: *value=1; break;                    /* date format DD/MM/YYYY */
    case 3: *value=1; break;                    /* 24-hour clock */
#ifdef _WIN32
    case 4: *value=(int32_t)(compat_utc_offset(time(NULL))/60); break;
#else
    case 4: { time_t now=time(NULL); struct tm t; localtime_r(&now,&t); *value=(int32_t)(t.tm_gmtoff/60); break; }
#endif
    case 5: *value=0; break;                    /* summer time */
    case 7: *value=0; break;                    /* parental level off */
    case 1000: {
        const char *v=getenv("SPARTAN_MENU_CONFIRM_SWAP");
        if (!v || !*v) v=getenv("SPARTAN_MENU_CONFIRM");
        int swapped=0;
        if (v && *v) {
            swapped=menu_confirm_is_swapped(v);
        } else {
            swapped=spartanportgpu_menu_confirm_swap();
        }
        *value=swapped ? 0 : 1;                 /* enter button: 1 = cross, 0 = circle */
        break;
    }
    default: fprintf(stderr,"STOP: unsupported system parameter %d\n",id); exit(21);
    }
    return 0;
}
static ABI int32_t system_status(unsigned char *status) {
    if (!status) return SYSTEM_PARAMETER;
    memset(status,0,12); /* event_num=0, no overlay, foreground, normal CPU mode */
    return 0;
}
static ABI int32_t system_event(void *event) { (void)event; return SYSTEM_NO_EVENT; }
static ABI int32_t hide_splash(void) { note("SystemService: splash screen hidden"); return 0; }
static ABI int32_t safe_area(float *info) { if (!info) return SYSTEM_PARAMETER; *info=1.0f; return 0; } /* full screen */
static ABI int32_t disable_music_player(void) { return 0; }
static ABI int32_t launch_browser(void) { note("SystemService: web browser request ignored (offline)"); return 0; }

/* ---- NetCtl / Net / Http / Ssl: no network ---- */
static int32_t net_errno;
static ABI int32_t net_init(void) { return 0; }
static ABI int32_t net_term(void) { return 0; }
static ABI int32_t *net_errno_loc(void) { return &net_errno; }
static ABI int32_t net_pool_create(const char *name,int size,int flags) { (void)name; (void)size; (void)flags; return new_id(); }
static ABI int32_t net_pool_destroy(int id) { (void)id; return 0; }
static ABI int32_t net_unreachable(void) { net_errno=51; return NET_ENETUNREACH; }
static ABI int32_t net_epoll_create(const char *name,int flags) { (void)name; (void)flags; return new_id(); }
static ABI int32_t net_epoll_destroy(int id) { (void)id; return 0; }
static ABI int32_t net_resolver_create(const char *name,int pool,int flags) { (void)name; (void)pool; (void)flags; return new_id(); }
static ABI int32_t net_resolver_destroy(int id) { (void)id; return 0; }
static ABI uint16_t net_htons(uint16_t v) { return htons(v); }
static ABI uint16_t net_ntohs(uint16_t v) { return ntohs(v); }
static ABI uint32_t net_htonl(uint32_t v) { return htonl(v); }
static ABI uint32_t net_ntohl(uint32_t v) { return ntohl(v); }
static ABI int32_t net_pton(int af,const char *src,void *dst) {
    if (af!=2) { net_errno=47; return NET_EINVAL; }
    return inet_pton(AF_INET,src,dst);
}
static ABI const char *net_ntop(int af,const void *src,char *dst,uint32_t size) {
    if (af!=2) { net_errno=47; return NULL; }
    return inet_ntop(AF_INET,src,dst,size);
}
static ABI int32_t netctl_state(int32_t *state) { if (!state) return NET_CTL_INVALID_ADDR; *state=0; return 0; }
static ABI int32_t netctl_info(int code,void *info) { (void)code; (void)info; return NET_CTL_NOT_CONNECTED; }
static ABI int32_t netctl_register(void *cb,void *arg,int32_t *cid) { (void)cb; (void)arg; if (!cid) return NET_CTL_INVALID_ADDR; *cid=new_id(); return 0; }
static ABI int32_t netctl_check(void) { return 0; }
static ABI int32_t netctl_unregister(int cid) { (void)cid; return 0; }
static ABI int32_t netctl_nat(uint32_t *info) {
    if (!info) return NET_CTL_INVALID_ADDR;
    info[1]=0; info[2]=3; info[3]=0; /* stun failed, NAT type 3, no mapped address */
    return 0;
}
static ABI int32_t lib_init_id(void) { return new_id(); }
static ABI int32_t ok_void(void) { return 0; }
static ABI int32_t http_fail(void) { return HTTP_NETWORK; }
/* Objects are created so setup code proceeds; any transfer fails as unplugged. */
static ABI int32_t http_object(void) { return new_id(); }
static ABI int32_t http_epoll(int32_t ctx,void **handle) {
    (void)ctx;
    if (!handle) return (int32_t)0x80431077; /* HTTP INVALID_VALUE */
    *handle=(void *)(uintptr_t)(0x100+new_id()); return 0;
}
static ABI int32_t http_wait(void *handle,void *events,int32_t max,int64_t timeout) {
    (void)handle; (void)events; (void)max;
#ifdef _WIN32
    if (timeout>0) compat_sleep_ns((uint64_t)timeout*1000);
#else
    if (timeout>0) { struct timespec t={timeout/1000000,(timeout%1000000)*1000}; nanosleep(&t,NULL); }
#endif
    return 0; /* no events: nothing is in flight */
}

/* ---- NP (PSN): signed out ---- */
static ABI int32_t np_state(int32_t user,int32_t *state) {
    if (!state) return NP_INVALID_ARGUMENT;
    (void)user; *state=1; /* SIGNED_OUT */
    return 0;
}
static ABI int32_t np_signed_out(void) { return NP_SIGNED_OUT; }
static ABI int32_t np_register(void *cb,void *arg) { (void)cb; (void)arg; return new_id(); }
static ABI void np_register_void(void *cb,void *arg) { (void)cb; (void)arg; }
static ABI int32_t np_request(const void *param) { (void)param; return new_id(); }
static ABI int32_t np_request_ctx(int32_t ctx,const void *param) { (void)ctx; (void)param; return new_id(); }
static ABI int32_t np_poll(int32_t request,int32_t *result) { (void)request; if (result) *result=NP_SIGNED_OUT; return 0; }
static ABI int32_t np_compare(const void *a,const void *b) {
    if (!a || !b) return NP_INVALID_ARGUMENT;
    return memcmp(a,b,16) ? (int32_t)0x80550609 : 0; /* NP_UTIL NOT_MATCH */
}

/* ---- Voice chat: ports exist, carry no audio ---- */
static ABI int32_t voice_port(void *param,uint32_t *port) { (void)param; if (!port) return (int32_t)0x8029000b; *port=(uint32_t)new_id(); return 0; }
static ABI int32_t voice_read(uint32_t port,void *data,uint32_t *size) { (void)port; (void)data; if (size) *size=0; return 0; }
static ABI int32_t voice_write(uint32_t port,const void *data,uint32_t *size) { (void)port; (void)data; (void)size; return 0; }
static ABI int32_t voice_info(uint32_t port,uint32_t *info) {
    (void)port;
    if (!info) return (int32_t)0x8029000b;
    memset(info,0,40); /* type, state=unconnected, no bytes available */
    return 0;
}

/* ---- Common dialogs: nothing is displayed; an opened dialog finishes. ---- */
typedef struct { const char *name; int initialized, status; uint32_t button; } Dialog;
static Dialog dialogs[]={{"CommonDialog",0,0,0},{"MsgDialog",0,0,0},{"SaveDataDialog",0,0,0},
                         {"NpProfileDialog",0,0,0},{"NpCommerceDialog",0,0,0},{"ImeDialog",0,0,0}};
#define DIALOG_RUNNING 2
#define DIALOG_FINISHED 3
#define DIALOG_NOT_FINISHED ((int32_t)0x80B80005)
#define DIALOG_PARAM_INVALID ((int32_t)0x80B8000A)
#define DIALOG_NOT_RUNNING ((int32_t)0x80B8000B)
#define DIALOG_ARG_NULL ((int32_t)0x80B8000D)
#define DIALOG_NOT_SUPPORTED ((int32_t)0x80B8000F)
static ABI int32_t common_init(void) { return 0; }
static int32_t dialog_init(int i) {
    if (dialogs[i].initialized) return (int32_t)0x80B80004;
    dialogs[i].initialized=1; dialogs[i].status=1; return 0;
}
static int32_t dialog_open(int i) {
    if (!dialogs[i].initialized) return DIALOG_NOT_INITIALIZED;
    printf("Runtime: %s opened; completed immediately (no dialog UI yet)\n",dialogs[i].name);
    dialogs[i].status=DIALOG_FINISHED; dialogs[i].button=1; return 0; /* OK / YES */
}
/* A progress bar shows the game's own work: it runs until the game closes it. */
static int32_t dialog_open_progress(int i) {
    if (!dialogs[i].initialized) return DIALOG_NOT_INITIALIZED;
    printf("Runtime: %s progress bar opened (runs until closed)\n",dialogs[i].name);
    dialogs[i].status=DIALOG_RUNNING; dialogs[i].button=0; return 0;
}
static int32_t dialog_close(int i) {
    if (dialogs[i].status!=DIALOG_RUNNING) return DIALOG_NOT_RUNNING;
    dialogs[i].status=DIALOG_FINISHED; return 0;
}
static int32_t dialog_progress(int i, uint32_t target) {
    if (dialogs[i].status!=DIALOG_RUNNING) return DIALOG_NOT_RUNNING;
    return target ? DIALOG_PARAM_INVALID : 0;
}
/* Result: result (OK), button, reserved; SaveDataDialog's begins with the mode. */
static int32_t dialog_result(int i, unsigned char *out, size_t offset) {
    if (dialogs[i].status!=DIALOG_FINISHED) return DIALOG_NOT_FINISHED;
    if (!out) return DIALOG_ARG_NULL;
    uint32_t values[2]={0,dialogs[i].button};
    memcpy(out+offset,values,8);
    return 0;
}
static int32_t dialog_status(int i) { return dialogs[i].status; }
static int32_t dialog_term(int i) {
    if (!dialogs[i].initialized) return DIALOG_NOT_INITIALIZED;
    dialogs[i].initialized=0; dialogs[i].status=0; return 0;
}
#define DIALOG(tag,i) \
    static ABI int32_t tag##_init(void) { return dialog_init(i); } \
    static ABI int32_t tag##_open(const void *p) { (void)p; return dialog_open(i); } \
    static ABI int32_t tag##_status(void) { return dialog_status(i); } \
    static ABI int32_t tag##_term(void) { return dialog_term(i); }
DIALOG(profile,3) DIALOG(commerce,4)
/* OrbisMsgDialogParam: BaseParam (48 bytes), size, mode (2 = progress bar).
 * OrbisSaveDataDialogParam: BaseParam, int32 size, mode (5 = progress bar). */
static int32_t dialog_open_mode(int i, const unsigned char *param, size_t mode_offset, uint32_t progress_mode) {
    if (!param) return DIALOG_ARG_NULL;
    uint32_t mode; memcpy(&mode,param+mode_offset,4);
    return mode==progress_mode ? dialog_open_progress(i) : dialog_open(i);
}
static ABI int32_t msg_init(void) { return dialog_init(1); }
static ABI int32_t msg_open(const unsigned char *p) { return dialog_open_mode(1,p,56,2); }
static ABI int32_t msg_status(void) { return dialog_status(1); }
static ABI int32_t msg_term(void) { return dialog_term(1); }
static ABI int32_t msg_close(void) { return dialog_close(1); }
static ABI int32_t msg_progress(uint32_t target, uint32_t value) { (void)value; return dialog_progress(1,target); }
static ABI int32_t msg_result(unsigned char *out) { return dialog_result(1,out,0); }
/* SaveDataDialog. OrbisSaveDataDialogParam: BaseParam (48), size, mode @52, dispType @56,
 * animParam @64, items @72, ..., userData @112. SaveDialogItems: userId @0, titleId @8,
 * dirName @16 (32-byte names), dirNameNum @24, newItem @32 (title @0, icon @8, size @16), focusPos @40.
 * A list (mode 1) is shown for the player to choose; every other mode answers for the
 * first listed save. The result names the chosen save ("" = the new item). */
#define SAVE_MODE_LIST 1
#define SAVE_RESULT_CANCELED 1
static struct {
    uint32_t mode, result, type;
    void *user_data;
    char (*dirs)[32], chosen[32];
    int dir_count, has_new, choosing, selected, full, hidden;
    unsigned char *new_icon;
    uint64_t new_icon_size;
} save_dialog;
#define SAVE_MANUAL_MAX 512 /* the saves of the player's that the list shows, and holds */
static char save_question[2800];
static const char *save_preview_path;
void runtime_savedata_preview_path(const char *path) { save_preview_path=path; }
/* The save list's texts go out in English; the overlay shows them in the game's language. */
/* Older saves contain single-byte accents; keep valid UTF-8 and convert legacy bytes. */
static void save_utf8(char *out, size_t size, const unsigned char *in, size_t limit) {
    size_t n=0;
    for (size_t i=0;i<limit && in[i] && n+4<size;) {
        uint32_t c=in[i];
        if (c>=0xC2 && c<=0xF4) {
            size_t want=c<0xE0 ? 2 : c<0xF0 ? 3 : 4;
            uint32_t value=c & (want==2 ? 31 : want==3 ? 15 : 7);
            size_t k=1;
            while (k<want && i+k<limit && (in[i+k]&0xC0)==0x80)
                value=(value<<6)|(in[i+k++]&63);
            if (k==want && value>=(want==2 ? 0x80u : want==3 ? 0x800u : 0x10000u) &&
                value<=0x10FFFF && !(value>=0xD800 && value<=0xDFFF)) {
                memcpy(out+n,in+i,want); n+=want; i+=want; continue;
            }
        }
        if ((c<32 && c!='\n') || (c>=0x7F && c<0xA0)) c='?';
        if (c<0x80) out[n++]=(char)c;
        else { out[n++]=(char)(0xC0|(c>>6)); out[n++]=(char)(0x80|(c&63)); }
        ++i;
    }
    out[n]=0;
}
/* Last-modified time (seconds) of a save; 0 when unavailable. */
static int64_t save_mtime(const char *dir) {
    if (!dir || !*dir) return 0;
    int64_t t=runtime_savedata_mtime(USER_ID,dir);
    if (t>0) return t;
    unsigned char param[RUNTIME_SAVE_PARAM_SIZE];
    if (runtime_savedata_param(USER_ID,dir,param)==0) {
        memcpy(&t,param+1288,8);
        if (t>0) return t;
    }
    return 0;
}
static void save_label(char *out, size_t size, const char *dir, int compact) {
    unsigned char param[RUNTIME_SAVE_PARAM_SIZE];
    const char *unknown="Difficulty / play time unavailable";
    if (runtime_savedata_param(USER_ID,dir,param)) {
        snprintf(out,size,"%s\n%s",compact ? "Location unavailable" : dir,unknown); return;
    }
    int64_t mtime=save_mtime(dir);
    if (mtime<=0) memcpy(&mtime,param+1288,8);
    time_t t=(time_t)mtime; struct tm tm;
#ifdef _WIN32
    int dated=mtime>0 && localtime_s(&tm,&t)==0;
#else
    int dated=mtime>0 && localtime_r(&t,&tm)!=NULL;
#endif
    char when[32]="";
    if (dated && !strftime(when,sizeof(when),"%d/%m/%Y %H:%M",&tm)) when[0]=0;
    char title[257], subtitle[257], detail[2049];
    save_utf8(title,sizeof(title),param,128);
    save_utf8(subtitle,sizeof(subtitle),param+128,128);
    save_utf8(detail,sizeof(detail),param+256,1024);
    if (compact) {
        snprintf(out,size,"%s\n%s\n%s",subtitle[0] ? subtitle : "Location unavailable",
                 when[0] ? when : "Date unavailable",detail[0] ? detail : unknown);
    } else snprintf(out,size,"%s\n%s%s%s\n%s",title[0] ? title : dir,subtitle,subtitle[0] ? "\n" : "",
             when[0] ? when : "Date unavailable",detail[0] ? detail : unknown);
}
/* The overlay's thread: only reads files, by name. */
static void save_row(const char *dir, char *text, size_t text_size, char *icon, size_t icon_size, char *photo, size_t photo_size) {
    icon[0]=0;
    if (!*dir) { snprintf(text,text_size,"%s","New save"); snprintf(photo,photo_size,"*"); return; }
    save_label(text,text_size,dir,0);
    if (runtime_savedata_icon(USER_ID,dir,icon,icon_size)) icon[0]=0;
    if (runtime_savedata_photo(USER_ID,dir,photo,photo_size)) photo[0]=0;
}
static int save_preset=-1;
static void save_show_list(int focus) {
    /* SPARTAN_LOAD_SAVE=<save dir> (perf harness only): the Load list picks that save without
     * opening, so no list stays on screen. */
    const char *pick=save_dialog.type==2 ? getenv("SPARTAN_LOAD_SAVE") : NULL;
    for (int i=0;pick && *pick && i<save_dialog.dir_count;++i)
        if (!strcmp(save_dialog.dirs[i],pick)) { save_preset=i+save_dialog.has_new; save_dialog.choosing=1; return; }
    const char **names=malloc(((size_t)save_dialog.dir_count+1)*sizeof(*names)); int n=0;
    if (names && save_dialog.has_new) names[n++]="";
    for (int i=0;names && i<save_dialog.dir_count;++i) names[n++]=save_dialog.dirs[i];
    char note[128]="", hidden[64]="";
    if (save_dialog.hidden) snprintf(hidden,sizeof(hidden),"Older saves not shown:\n%d",save_dialog.hidden);
    if (save_dialog.full) snprintf(note,sizeof(note),"Save limit reached: overwrite a save%s",hidden[0] ? "\n\n" : "");
    strncat(note,hidden,sizeof(note)-strlen(note)-1);
    const char *title=save_dialog.type==1 ? "Save game"
                      : save_dialog.type==2 ? "Load game" : "Delete save";
    save_dialog.choosing=n && spartanportgpu_choice_begin(title,names,n,focus,save_row,note) ? 1 : 0;
    free(names);
    if (!save_dialog.choosing) {
        save_dialog.result=SAVE_RESULT_CANCELED;
        dialogs[2].status=DIALOG_FINISHED; dialogs[2].button=0;
    } else dialogs[2].status=DIALOG_RUNNING;
}
static ABI int32_t save_init(void) { return dialog_init(2); }
static void save_read_preview(void) {
    static const char prefix[]="/app0/EXEC/ICONS/SAVEDATA/SAVEPT";
    const char *path=save_preview_path;
    const size_t head=sizeof(prefix)-1;
    if (!path || strnlen(path,128)!=head+6 || strncmp(path,prefix,head) ||
        path[head]<'0' || path[head]>'9' || path[head+1]<'0' || path[head+1]>'9' || strcmp(path+head+2,".PNG")) return;
    int64_t fd=runtime_file_open(path,0,0);
    if (fd<0) return;
    const size_t limit=4u*1024u*1024u;
    unsigned char *png=malloc(limit+1);
    int64_t size=png ? runtime_file_read((int)fd,png,limit+1) : -1;
    runtime_file_close((int)fd);
    if (size>0 && (uint64_t)size<=limit) {
        save_dialog.new_icon=png; save_dialog.new_icon_size=(uint64_t)size;
    } else free(png);
}
typedef struct { char name[32]; int64_t mtime; } SaveSortEntry;
/* Newest first; deterministic tie-breaking by name for equal timestamps.
 * Missing and invalid timestamps (mtime <= 0) form a single category at the bottom. */
static int save_sort_compare(const void *a, const void *b) {
    const SaveSortEntry *x=(const SaveSortEntry *)a;
    const SaveSortEntry *y=(const SaveSortEntry *)b;
    int x_valid=x->mtime>0, y_valid=y->mtime>0;
    if (x_valid!=y_valid) return x_valid ? -1 : 1;
    if (!x_valid) return strcmp(x->name,y->name);
    if (x->mtime!=y->mtime) return x->mtime>y->mtime ? -1 : 1;
    return strcmp(x->name,y->name);
}
static void save_sort_dirs(void) {
    if (save_dialog.dir_count<=1) return;
    SaveSortEntry *entries=malloc((size_t)save_dialog.dir_count*sizeof(*entries));
    if (!entries) return; /* the list stays unsorted */
    for (int i=0;i<save_dialog.dir_count;++i) {
        memcpy(entries[i].name,save_dialog.dirs[i],32);
        entries[i].name[31]=0;
        entries[i].mtime=save_mtime(entries[i].name);
    }
    qsort(entries,(size_t)save_dialog.dir_count,sizeof(SaveSortEntry),save_sort_compare);
    for (int i=0;i<save_dialog.dir_count;++i) memcpy(save_dialog.dirs[i],entries[i].name,32);
    free(entries);
}
/* The saves to list. The player's list to save or load has every one on the disk, read here: the game's
 * own list is too small (src/runtime_savedata.c, reduce_for_game). Its autosave is listed when the game
 * lists it: to load, not to save. Any other dialog, and a folder that cannot be read, has the game's names. */
static void save_take_dirs(const char *dirs, uint32_t count) {
    const int listing=save_dialog.mode==SAVE_MODE_LIST && (save_dialog.type==1 || save_dialog.type==2);
    int manuals=listing ? runtime_savedata_manuals(USER_ID,&save_dialog.dirs) : -1;
    if (!dirs) count=0;
    if (manuals<0) {
        if (count>SAVE_MANUAL_MAX) count=SAVE_MANUAL_MAX;
        save_dialog.dirs=calloc((size_t)count+1,32);
        for (uint32_t i=0;save_dialog.dirs && i<count;++i)
            if (dirs[i*32]) memcpy(save_dialog.dirs[save_dialog.dir_count++],dirs+i*32,31);
        return;
    }
    save_dialog.dir_count=manuals;
    for (uint32_t i=0;i<count;++i)
        if (!strncmp(dirs+i*32,"AUTOSAVE",32)) { strcpy(save_dialog.dirs[save_dialog.dir_count++],"AUTOSAVE"); break; }
    save_dialog.full=save_dialog.type==1 && manuals>=SAVE_MANUAL_MAX;
    if (save_dialog.full) save_dialog.has_new=0;
}
/* Sorted, the oldest beyond the limit are left out; they stay on the disk. */
static void save_limit_dirs(void) {
    int kept=0, manuals=0;
    for (int i=0;i<save_dialog.dir_count;++i) {
        if (strcmp(save_dialog.dirs[i],"AUTOSAVE") && manuals++>=SAVE_MANUAL_MAX) { ++save_dialog.hidden; continue; }
        if (kept!=i) memcpy(save_dialog.dirs[kept],save_dialog.dirs[i],32);
        ++kept;
    }
    save_dialog.dir_count=kept;
}
static ABI int32_t save_open(const unsigned char *p) {
    if (!p) return DIALOG_ARG_NULL;
    if (!dialogs[2].initialized) return DIALOG_NOT_INITIALIZED;
    free(save_dialog.new_icon);
    free(save_dialog.dirs);
    memset(&save_dialog,0,sizeof(save_dialog));
    memcpy(&save_dialog.mode,p+52,4);
    memcpy(&save_dialog.type,p+56,4);
    memcpy(&save_dialog.user_data,p+112,8);
    const unsigned char *items; memcpy(&items,p+72,8);
    if (items) {
        const char *dirs; uint32_t count; const void *new_item;
        memcpy(&dirs,items+16,8); memcpy(&count,items+24,4); memcpy(&new_item,items+32,8);
        save_dialog.has_new=new_item!=NULL;
        save_take_dirs(dirs,count);
        if (new_item && save_dialog.mode==SAVE_MODE_LIST && save_dialog.type==1) {
            const unsigned char *icon; uint64_t size;
            memcpy(&icon,(const unsigned char *)new_item+8,8);
            memcpy(&size,(const unsigned char *)new_item+16,8);
            if (icon && size && size<=4u*1024u*1024u) {
                save_dialog.new_icon=malloc((size_t)size);
                if (save_dialog.new_icon) {
                    memcpy(save_dialog.new_icon,icon,(size_t)size);
                    save_dialog.new_icon_size=size;
                }
            }
        }
    }
    if (save_dialog.dir_count) memcpy(save_dialog.chosen,save_dialog.dirs[0],32);
    if (save_dialog.mode!=SAVE_MODE_LIST) return dialog_open_mode(2,p,52,5);
    if (save_dialog.type==1) spartanportgpu_save_photo_take();
    if (save_dialog.type==1 && !save_dialog.new_icon) save_read_preview();
    save_sort_dirs();
    save_limit_dirs();
    if (save_dialog.dir_count) memcpy(save_dialog.chosen,save_dialog.dirs[0],32);
    save_show_list(0);
    return 0;
}
static ABI int32_t save_status(void) {
    if (save_dialog.choosing) {
        int choice=save_preset>=0 ? save_preset : spartanportgpu_choice_poll();
        save_preset=-1;
        if (choice!=-1) {
            if (save_dialog.choosing==2) {
                if (choice!=0) { save_show_list(save_dialog.selected); return dialog_status(2); }
                choice=save_dialog.selected;
            } else if (choice>=save_dialog.has_new && choice<save_dialog.dir_count+save_dialog.has_new && save_dialog.type==1) {
                save_dialog.selected=choice;
                int dir=choice-save_dialog.has_new;
                char metadata[2700];
                save_label(metadata,sizeof(metadata),save_dialog.dirs[dir],1);
                snprintf(save_question,sizeof(save_question),"%s\n\n%s",
                         "Overwrite this save?",
                         metadata);
                const char *options[]={"Overwrite","Cancel"};
                if (spartanportgpu_choice_confirm(save_question,options,2,1,save_dialog.new_icon,save_dialog.new_icon_size,
                                                 "New save","Preview unavailable")) {
                    save_dialog.choosing=2; return dialog_status(2);
                }
                choice=-2;
            }
            if (choice>=save_dialog.dir_count+save_dialog.has_new) choice=-2;
            save_dialog.choosing=0;
            dialogs[2].status=DIALOG_FINISHED;
            if (choice<0) { save_dialog.result=SAVE_RESULT_CANCELED; dialogs[2].button=0; }
            else {
                int dir=choice-save_dialog.has_new;
                if (dir>=0) memcpy(save_dialog.chosen,save_dialog.dirs[dir],32);
                else save_dialog.chosen[0]=0; /* the new item has no name */
                dialogs[2].button=1;
            }
            printf("Runtime: SaveDataDialog list: %s%s\n",choice<0 ? "cancelled" : "chose ",
                   choice<0 ? "" : save_dialog.chosen[0] ? save_dialog.chosen : "new save");
        }
    }
    return dialog_status(2);
}
static void save_release_icon(void) {
    free(save_dialog.new_icon); save_dialog.new_icon=NULL; save_dialog.new_icon_size=0;
}
static ABI int32_t save_term(void) { save_release_icon(); save_dialog.choosing=0; return dialog_term(2); }
static ABI int32_t save_close(void) { save_release_icon(); save_dialog.choosing=0; return dialog_close(2); }
static ABI int32_t save_progress(uint32_t target, uint32_t rate) { (void)rate; return dialog_progress(2,target); }
/* OrbisSaveDataDialogResult: mode, result, buttonId, dirName* @16, param* @24, userData @32. */
static ABI int32_t save_result(unsigned char *out) {
    int32_t r=dialog_result(2,out,4);
    if (r) return r;
    memcpy(out,&save_dialog.mode,4);
    memcpy(out+4,&save_dialog.result,4);
    char *dir; unsigned char *param;
    memcpy(&dir,out+16,8); memcpy(&param,out+24,8);
    const char *name=save_dialog.result ? "" : save_dialog.chosen;
    if (dir) { memset(dir,0,32); memcpy(dir,name,strnlen(name,31)); }
    if (param && name[0]) runtime_savedata_param(USER_ID,name,param);
    memcpy(out+32,&save_dialog.user_data,8);
    return 0;
}
static ABI int32_t save_ready(void) { return 1; }
static ABI int32_t profile_result(void *result) { if (result) memset(result,0,4); return 0; }
/* ImeDialog: text typed on the keyboard into the game window (title bar shows it).
 * OrbisImeDialogParam: user, type, languages(8), enter label, method, filter,
 * option, max length, char16 buffer, position, alignment, placeholder, title. */
typedef struct {
    int32_t user; uint32_t type; uint64_t languages; uint32_t enter_label, input_method;
    void *filter; uint32_t option, max_length; uint16_t *buffer;
    float x, y; uint32_t halign, valign; const uint16_t *placeholder, *title; int8_t reserved[16];
} ImeParam;
static struct { int running, finished, end_status; uint16_t *buffer; uint32_t max_length; } ime;
static size_t utf16_to_utf8(const uint16_t *in, size_t limit, char *out, size_t size) {
    size_t n=0;
    for (size_t i=0; in && i<limit && in[i] && n+4<size; ++i) {
        uint32_t c=in[i];
        if (c>=0xD800 && c<0xDC00 && i+1<limit && in[i+1]>=0xDC00 && in[i+1]<0xE000) { c=0x10000+((c-0xD800)<<10)+(in[i+1]-0xDC00); ++i; }
        if (c<0x80) out[n++]=(char)c;
        else if (c<0x800) { out[n++]=(char)(0xC0|c>>6); out[n++]=(char)(0x80|(c&63)); }
        else if (c<0x10000) { out[n++]=(char)(0xE0|c>>12); out[n++]=(char)(0x80|((c>>6)&63)); out[n++]=(char)(0x80|(c&63)); }
        else { out[n++]=(char)(0xF0|c>>18); out[n++]=(char)(0x80|((c>>12)&63)); out[n++]=(char)(0x80|((c>>6)&63)); out[n++]=(char)(0x80|(c&63)); }
    }
    out[n]=0; return n;
}
static void utf8_to_utf16(const char *in, uint16_t *out, uint32_t max) {
    uint32_t n=0;
    for (const unsigned char *p=(const unsigned char *)in; *p && n<max;) {
        uint32_t c; int extra;
        if (*p<0x80) { c=*p; extra=0; } else if ((*p&0xE0)==0xC0) { c=*p&31; extra=1; }
        else if ((*p&0xF0)==0xE0) { c=*p&15; extra=2; } else { c=*p&7; extra=3; }
        ++p;
        for (int k=0;k<extra && (*p&0xC0)==0x80;++k) c=(c<<6)|(*p++&63);
        if (c>=0x10000) { if (n+2>max) break; c-=0x10000; out[n++]=(uint16_t)(0xD800+(c>>10)); out[n++]=(uint16_t)(0xDC00+(c&1023)); }
        else out[n++]=(uint16_t)c;
    }
    out[n<max ? n : max]=0;
}
static void ime_complete(int end_status, const char *text) {
    if (!end_status && ime.buffer && ime.max_length) utf8_to_utf16(text,ime.buffer,ime.max_length);
    ime.end_status=end_status; ime.finished=1; ime.running=0;
    printf("Runtime: ImeDialog %s%s%s\n",end_status ? "cancelled" : "text: ",end_status ? "" : text,"");
}
static ABI int32_t ime_init(const ImeParam *param, const void *extended) {
    (void)extended;
    if (!param || !param->buffer || !param->max_length) return (int32_t)0x80BC0004; /* IME INVALID_ADDRESS */
    if (ime.running) return (int32_t)0x80BC0003;                                  /* BUSY */
    memset(&ime,0,sizeof(ime));
    ime.buffer=param->buffer; ime.max_length=param->max_length; ime.running=1;
    char initial[512], prompt[256];
    utf16_to_utf8(param->buffer,param->max_length,initial,sizeof(initial));
    utf16_to_utf8(param->title,128,prompt,sizeof(prompt));
    const char *preset=getenv("SPARTAN_IME_TEXT");
    if (preset) { ime_complete(0,preset); return 0; }
    /* An empty field starts with the user name: a controller alone can accept it (the port
     * has no on-screen keyboard). */
    const char *start=initial[0] ? initial : USER_NAME;
    if (!spartanportgpu_text_input_begin(start,prompt[0] ? prompt : "Text")) ime_complete(0,start);
    else printf("Runtime: ImeDialog opened: shown on screen; keyboard Enter or Cross accepts, Esc or Circle cancels\n");
    return 0;
}
static ABI int32_t ime_status(void) {
    if (ime.running) {
        char text[512];
        int state=spartanportgpu_text_input_poll(text,sizeof(text));
        if (state) ime_complete(state==1 ? 0 : 1,text);
    }
    return ime.running ? 1 : ime.finished ? 2 : 0; /* Running / Finished / None */
}
static ABI int32_t ime_result(uint32_t *result) {
    if (!ime.finished) return (int32_t)0x80BC0101; /* DIALOG NOT_FINISHED */
    if (result) *result=(uint32_t)ime.end_status;
    return 0;
}
static ABI int32_t ime_term(void) { memset(&ime,0,sizeof(ime)); return 0; }

/* ---- Trophies: unlocks are kept on disk and reported back to the game ----
 * The count of trophies and their icons (TROP000.PNG, TROP001.PNG...) come from the game's
 * own sce_sys/trophy/trophy00.trp. The unlocked set is saved in <user dir>/trophies.dat
 * (user dir: SPARTAN_USER_DIR, or "user"). The texts come from <user dir>/trophy_texts.txt (written by the
 * launcher in its language) or, without it, from a hand-made trophy_names.txt. */
#define TROPHY_MAX 128
#define TROPHY_ALREADY_UNLOCKED ((int32_t)0x80551609)
static uint32_t trophy_flags[4];
static uint32_t trophy_total;
static int trophy_ready;
static int trophy_unread;             /* trophies.dat is there but could not be read: not written until it is */
static unsigned char trophy_raw[16]; /* what it held, */
static size_t trophy_raw_size;       /* and how much of it (16; less: cut short) */

static const char *trophy_dir(void) {
    const char *dir=getenv("SPARTAN_USER_DIR");
    if (dir && dir[0]) return dir;
    const char *rf=runtime_file_user_dir();
    if (rf && rf[0]) return rf;
    return "user";
}
static const char *trophy_state_path(void) {
    static char path[512];
    snprintf(path,sizeof(path),"%s/trophies.dat",trophy_dir());
    return path;
}
static uint32_t trp_be32(const unsigned char *p) { return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3]; }
static int trophy_write(const char *path,const void *data,size_t size) {
    static AtomicFile file; /* lock held */
    if (!atomic_file_open(&file,path,"wb")) {
        fwrite(data,1,size,file.file);
        if (!atomic_file_commit(&file)) return 1;
    }
    printf("Runtime: trophies: cannot write %s; the old file stays\n",path);
    return 0;
}
static void trophy_save(void) {
    const char *path=trophy_state_path();
    if (trophy_unread) { printf("Runtime: trophies: not saved yet, %s still cannot be read\n",path); return; }
    if (trophy_raw_size<sizeof(trophy_raw)) {
        char damaged[600];
        snprintf(damaged,sizeof(damaged),"%s.damaged",path);
        if (!trophy_write(damaged,trophy_raw,trophy_raw_size)) return;
        trophy_raw_size=sizeof(trophy_raw);
    }
    trophy_write(path,trophy_flags,sizeof(trophy_flags));
}
/* Adds the trophies on disk to trophy_flags; no file is the normal first start. A file cut short gives
 * the trophies it still has, as the launcher reads it, and trophy_save keeps a copy of it. */
static void trophy_read(void) {
    const char *path=trophy_state_path();
    int was_unread=trophy_unread;
    trophy_unread=0;
    memset(trophy_raw,0,sizeof(trophy_raw)); trophy_raw_size=sizeof(trophy_raw);
    FILE *f=fopen(path,"rb");
    if (f) {
        trophy_raw_size=fread(trophy_raw,1,sizeof(trophy_raw),f);
        trophy_unread=ferror(f)!=0;
        fclose(f);
    } else trophy_unread=errno!=ENOENT;
    if (trophy_unread) {
        if (!was_unread) printf("Runtime: trophies: cannot read %s; it is left as it is, and new trophies are saved once it can be read\n",path);
        return;
    }
    if (trophy_raw_size<sizeof(trophy_raw)) printf("Runtime: trophies: %s is damaged (%u of 16 bytes); the next trophy keeps a copy of it as trophies.dat.damaged\n",path,(unsigned)trophy_raw_size);
    uint32_t saved[4];
    memcpy(saved,trophy_raw,sizeof(saved));
    for (int i=0;i<4;i++) trophy_flags[i]|=saved[i];
}
/* The whole trophy00.trp stays in memory (about 3 MB): trophy_icon() hands the overlay the PNG of
 * the trophy that was just unlocked. */
static int trophy_ids[TROPHY_MAX]; /* ids of the icons in the TRP, ascending */
static uint32_t trophy_id_count;
static unsigned char *trp_data;
static uint64_t trp_size;
static uint32_t trp_files, trp_elem;

static uint64_t trp_be64(const unsigned char *p) { return (uint64_t)trp_be32(p)<<32 | trp_be32(p+4); }
/* The PNG of trophy `id` (TROP000.PNG, TROP001.PNG...) inside the TRP, or 0. */
static int trophy_icon(int32_t id,const unsigned char **png,uint64_t *size) {
    char want[16];
    snprintf(want,sizeof(want),"TROP%03d.PNG",id);
    for (uint32_t i=0;trp_data && i<trp_files;i++) {
        uint64_t entry=0x60+(uint64_t)i*trp_elem;
        if (entry+0x30>trp_size) break;
        const unsigned char *e=trp_data+entry;
        if (strncmp((const char *)e,want,32)) continue;
        uint64_t off=trp_be64(e+0x20), len=trp_be64(e+0x28);
        if (off>trp_size || len>trp_size-off || !len) return 0;
        *png=trp_data+off; *size=len;
        return 1;
    }
    return 0;
}
/* Texts: <user dir>/trophy_texts.txt (the launcher writes it in its language on every start) or, when
 * there is none, <user dir>/trophy_names.txt. One "ID=Name | Description" per line (the description is
 * optional), "@label=text" for the labels of the notice and of the trophy list, # starts a comment. */
#define TROPHY_LABELS 20
static const char *const trophy_label_keys[TROPHY_LABELS]={"heading","notice","unlocked","locked","all","only_unlocked","only_locked","counter","hint",
    "notifications","order_list","order_common","order_rare","rarity","common","rare","very_rare","ultra_rare","hint_order","hint_notifications"};
static char trophy_label[TROPHY_LABELS][200];
static char trophy_names[TROPHY_MAX][64];
static char trophy_details[TROPHY_MAX][160];
static FILE *trophy_open_text(char *path,size_t size) {
    const char *dir=trophy_dir();
    static const char *const files[2]={"trophy_texts.txt","trophy_names.txt"};
    for (int i=0;i<2;i++) {
        snprintf(path,size,"%s/%s",dir,files[i]);
        FILE *f=fopen(path,"rb");
        if (f) return f;
    }
    return 0;
}
static void trophy_load_names(void) {
    char path[512];
    FILE *f=trophy_open_text(path,sizeof(path));
    if (!f) return;
    char line[512];
    unsigned loaded=0;
    while (fgets(line,sizeof(line),f)) {
        char *p=line;
        if ((unsigned char)p[0]==0xEF && (unsigned char)p[1]==0xBB && (unsigned char)p[2]==0xBF) p+=3; /* UTF-8 BOM */
        if (*p=='#') continue;
        char *eq=strchr(p,'=');
        if (!eq) continue;
        char *value=eq+1;
        size_t n=strlen(value);
        while (n && (value[n-1]=='\n' || value[n-1]=='\r' || value[n-1]==' ')) value[--n]=0;
        while (*value==' ') value++;
        if (*p=='@') {
            *eq=0;
            for (int k=0;k<TROPHY_LABELS;k++) if (!strcmp(p+1,trophy_label_keys[k])) snprintf(trophy_label[k],sizeof(trophy_label[k]),"%s",value);
            continue;
        }
        char *end; long id=strtol(p,&end,10);
        if (end==p || id<0 || id>=TROPHY_MAX) continue;
        char *detail="";
        char *bar=strchr(value,'|');
        if (bar) {
            *bar=0; detail=bar+1;
            while (*detail==' ') detail++;
            size_t d=strlen(detail);
            while (d && detail[d-1]==' ') detail[--d]=0;
            size_t m=strlen(value);
            while (m && value[m-1]==' ') value[--m]=0;
        }
        if (!*value) continue;
        snprintf(trophy_names[id],sizeof(trophy_names[id]),"%s",value);
        snprintf(trophy_details[id],sizeof(trophy_details[id]),"%s",detail);
        loaded++;
    }
    fclose(f);
    printf("Runtime: trophies: %u texts read from %s\n",loaded,path);
}
static void trophy_load_once(void) {
    if (trophy_ready) {
        if (!trophy_unread) return;
        trophy_read();
        if (!trophy_unread) trophy_save(); /* the trophies unlocked meanwhile */
        return;
    }
    trophy_ready=1;
    trophy_read();
    trophy_load_names();
    int fd=(int)runtime_file_open("/app0/sce_sys/trophy/trophy00.trp",0,0);
    if (fd<0) { note("trophies: trophy00.trp not found, trophy count unknown"); return; }
    const uint64_t limit=32u<<20;
    uint64_t cap=4u<<20, got=0;
    unsigned char *buf=malloc(cap);
    while (buf) {
        if (got==cap) {
            if (cap>=limit) break;
            unsigned char *bigger=realloc(buf,cap*2);
            if (!bigger) break;
            buf=bigger; cap*=2;
        }
        int64_t n=(int64_t)runtime_file_read(fd,buf+got,cap-got);
        if (n<=0) break;
        got+=(uint64_t)n;
    }
    runtime_file_close(fd);
    /* TRP header (big endian): magic DC A2 4D 00, files_count at 0x10, element_size at 0x14;
     * the entries start at 0x60 and each is a 32-byte file name, offset (u64), size (u64). */
    if (!buf || got<0x60 || buf[0]!=0xDC || buf[1]!=0xA2 || buf[2]!=0x4D || buf[3]!=0x00) { note("trophies: unexpected trophy00.trp header"); free(buf); return; }
    uint32_t files=trp_be32(buf+0x10), elem=trp_be32(buf+0x14);
    if (elem<0x30 || elem>0x100) { note("trophies: unexpected trophy00.trp entry size"); free(buf); return; }
    trp_data=buf; trp_size=got; trp_files=files; trp_elem=elem;
    uint32_t total=0;
    for (uint32_t i=0;i<files;i++) {
        uint64_t off=0x60+(uint64_t)i*elem;
        if (off+32>got) break;
        const char *name=(const char *)buf+off;
        if (!strncmp(name,"TROP",4) && name[4]>='0' && name[4]<='9' && name[5]>='0' && name[5]<='9' && name[6]>='0' && name[6]<='9' && !strncmp(name+7,".PNG",5)) {
            int id=(name[4]-'0')*100+(name[5]-'0')*10+(name[6]-'0');
            if (id<TROPHY_MAX && total<TROPHY_MAX) trophy_ids[total++]=id;
        }
    }
    trophy_total=total;
    trophy_id_count=total;
    printf("Runtime: trophies: %u in trophy00.trp, %u already unlocked\n",total,
        (unsigned)(__builtin_popcount(trophy_flags[0])+__builtin_popcount(trophy_flags[1])+__builtin_popcount(trophy_flags[2])+__builtin_popcount(trophy_flags[3])));
    /* The in-game list (F8 / R3+R2) and the notice labels: the texts above, the icons from the TRP. */
    static SpartanGpuTrophyInfo infos[TROPHY_MAX];
    for (uint32_t i=0;i<total;i++) {
        int id=trophy_ids[i];
        if (!trophy_names[id][0]) snprintf(trophy_names[id],sizeof(trophy_names[id]),"Trophy ID %d",id);
        const unsigned char *png=0; uint64_t png_size=0;
        if (!trophy_icon(id,&png,&png_size)) { png=0; png_size=0; }
        infos[i].id=id; infos[i].name=trophy_names[id]; infos[i].detail=trophy_details[id];
        infos[i].png=png; infos[i].png_size=png_size;
    }
    /* SpartanGpuTrophyLabels: one pointer per key, in the order of trophy_label_keys (0: English). */
    const char *label_texts[TROPHY_LABELS];
    for (int k=0;k<TROPHY_LABELS;k++) label_texts[k]=trophy_label[k][0] ? trophy_label[k] : 0;
    SpartanGpuTrophyLabels labels;
    _Static_assert(sizeof(labels)==sizeof(label_texts),"one label pointer per key");
    memcpy(&labels,label_texts,sizeof(labels));
    spartanportgpu_trophy_setup(&labels,infos,(int)total,(const volatile uint32_t *)trophy_flags);
}
static ABI int32_t trophy_context(int32_t *ctx,int32_t user,uint32_t label,uint64_t options) {
    (void)user; (void)label; (void)options;
    if (!ctx) return TROPHY_INVALID;
    *ctx=new_id(); return 0;
}
static ABI int32_t trophy_handle(int32_t *handle) { if (!handle) return TROPHY_INVALID; *handle=new_id(); return 0; }
static ABI int32_t trophy_register(int32_t ctx,int32_t handle,uint64_t options) {
    (void)ctx; (void)handle; (void)options;
    pthread_mutex_lock(&lock); trophy_load_once(); pthread_mutex_unlock(&lock);
    return 0;
}
/* The notice of an unlocked trophy: its name, description and icon (lock not held). */
static void trophy_notify(int32_t id) {
    char notice[64], detail[sizeof(trophy_details[0])];
    const unsigned char *png=0; uint64_t png_size=0;
    pthread_mutex_lock(&lock);
    if (trophy_names[id][0]) snprintf(notice,sizeof(notice),"%s",trophy_names[id]);
    else snprintf(notice,sizeof(notice),"Trophy ID %d",id);
    snprintf(detail,sizeof(detail),"%s",trophy_details[id]);
    int has_icon=trophy_icon(id,&png,&png_size);
    pthread_mutex_unlock(&lock);
    spartanportgpu_toast_trophy(id,notice,detail,has_icon ? png : 0,has_icon ? png_size : 0);
}
/* On a PlayStation the system grants the platinum (id 0) with the last trophy: 1 when every other
 * trophy of the package is unlocked and this call just unlocked the platinum. Lock held. */
static int trophy_grant_platinum(void) {
    int has_platinum=0;
    if (trophy_flags[0]&1u) return 0;
    for (uint32_t i=0;i<trophy_id_count;i++) {
        int t=trophy_ids[i];
        if (t==0) { has_platinum=1; continue; }
        if (!(trophy_flags[t/32]>>(t%32)&1u)) return 0;
    }
    if (!has_platinum) return 0;
    trophy_flags[0]|=1u;
    trophy_save();
    return 1;
}
int spartanport_new_game_geared(void);  /* runtime_new_game.c */
static ABI int32_t trophy_unlock(int32_t ctx,int32_t handle,int32_t id,int32_t *platinum) {
    (void)ctx; (void)handle;
    if (platinum) *platinum=-1;
    if (id<0 || id>=TROPHY_MAX) return TROPHY_INVALID;
    /* New Game+ hands out the gear these two are for (something fully upgraded, everything).
     * shortcut: the game asks once a session, so a normal save loaded later in it gets them only after a restart. */
    if ((id==19 || id==29) && spartanport_new_game_geared()) return 0;
    pthread_mutex_lock(&lock);
    trophy_load_once();
    uint32_t bit=1u<<(id%32);
    int already=(trophy_flags[id/32]&bit)!=0;
    int platinum_now=0;
    if (!already) {
        trophy_flags[id/32]|=bit;
        trophy_save();
        platinum_now=id!=0 && trophy_grant_platinum();
    }
    pthread_mutex_unlock(&lock);
    if (already) return TROPHY_ALREADY_UNLOCKED;
    printf("Runtime: trophy %d unlocked\n",id);
    trophy_notify(id);
    if (platinum_now) {
        if (platinum) *platinum=0;
        printf("Runtime: trophy 0 (platinum) unlocked\n");
        trophy_notify(0);
    }
    return 0;
}
static ABI int32_t trophy_game_info(int32_t ctx,int32_t handle,void *details,void *data) {
    (void)ctx; (void)handle;
    if (details) { uint64_t size; memcpy(&size,details,8); memset((char *)details+8,0,size>8 && size<4096 ? size-8 : 0); }
    if (data) { uint64_t size; memcpy(&size,data,8); memset((char *)data+8,0,size>8 && size<4096 ? size-8 : 0); }
    return 0;
}
static ABI int32_t trophy_info(int32_t ctx,int32_t handle,int32_t id,void *details,void *data) {
    (void)id; return trophy_game_info(ctx,handle,details,data);
}
static ABI int32_t trophy_unlock_state(int32_t ctx,int32_t handle,uint32_t *flags,uint32_t *count) {
    if (!flags || !count) return TROPHY_INVALID;
    if (ctx<=0 || handle<=0) return TROPHY_INVALID;
    pthread_mutex_lock(&lock);
    trophy_load_once();
    memcpy(flags,trophy_flags,16); *count=trophy_total;
    pthread_mutex_unlock(&lock);
    return 0;
}
static ABI int32_t trophy_release(int32_t id) { return id>0 ? 0 : TROPHY_INVALID; }

/* ---- PlayGo: fully installed package ---- */
static int playgo_handle, playgo_chunks=-1;
static ABI int32_t playgo_init(const void *params) {
    (void)params;
    int fd=(int)runtime_file_open("/app0/sce_sys/playgo-chunk.dat",0,0);
    unsigned char header[12];
    playgo_chunks=1;
    if (fd>=0) {
        if (runtime_file_read(fd,header,sizeof(header))==sizeof(header)) playgo_chunks=header[10]|header[11]<<8;
        runtime_file_close(fd);
    }
    printf("Runtime: PlayGo initialized; %d chunks, all installed locally\n",playgo_chunks);
    return 0;
}
static ABI int32_t playgo_open(int32_t *handle,const void *param) {
    (void)param;
    if (!handle) return PLAYGO_BAD_POINTER;
    playgo_handle=1; *handle=1; return 0;
}
static ABI int32_t playgo_chunk_ids(int32_t handle,uint16_t *ids,uint32_t count,uint32_t *out) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!out) return PLAYGO_BAD_POINTER;
    if (ids && !count) return PLAYGO_BAD_SIZE;
    if (!ids) { *out=(uint32_t)playgo_chunks; return 0; }
    uint32_t n=count<(uint32_t)playgo_chunks ? count : (uint32_t)playgo_chunks;
    for (uint32_t i=0;i<n;++i) ids[i]=(uint16_t)i;
    *out=n; return 0;
}
static ABI int32_t playgo_locus(int32_t handle,const uint16_t *ids,uint32_t count,int8_t *loci) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!ids || !loci) return PLAYGO_BAD_POINTER;
    if (!count) return PLAYGO_BAD_SIZE;
    for (uint32_t i=0;i<count;++i) {
        if (ids[i]>=playgo_chunks) return PLAYGO_BAD_CHUNK;
        loci[i]=3; /* LocalFast */
    }
    return 0;
}
static ABI int32_t playgo_speed(int32_t handle,int32_t speed) { (void)speed; return handle==playgo_handle && handle ? 0 : PLAYGO_BAD_HANDLE; }
static ABI int32_t playgo_get_speed(int32_t handle,int32_t *speed) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!speed) return PLAYGO_BAD_POINTER;
    *speed=2; return 0; /* Full: nothing left to install */
}
/* Progress of installed chunks: done (1 of 1, never a zero total to divide by). */
static ABI int32_t playgo_progress(int32_t handle,const uint16_t *ids,uint32_t count,uint64_t *out) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!ids || !out) return PLAYGO_BAD_POINTER;
    if (!count) return PLAYGO_BAD_SIZE;
    for (uint32_t i=0;i<count;++i) if (ids[i]>=playgo_chunks) return PLAYGO_BAD_CHUNK;
    out[0]=out[1]=1; return 0;
}
static ABI int32_t playgo_todo(int32_t handle,const void *list,uint32_t count) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!list) return PLAYGO_BAD_POINTER;
    return count ? 0 : PLAYGO_BAD_SIZE; /* everything is installed: nothing to schedule */
}
static ABI int32_t playgo_close(int32_t handle) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    playgo_handle=0; return 0;
}
static ABI int32_t playgo_terminate(void) { playgo_handle=0; return 0; }

/* ---- DiscMap: the game is fully installed, no disc bitmap exists ---- */
#define DISC_MAP_NO_BITMAP ((int32_t)0x81100004)
static ABI int32_t discmap_on_hdd(const char *path,int64_t offset,int64_t size,int32_t *result) {
    (void)path; (void)offset; (void)size; (void)result; return DISC_MAP_NO_BITMAP;
}
static ABI int32_t discmap_8a82(const char *path,int64_t offset,int64_t size,int32_t *flags,int32_t *r1,int32_t *r2) {
    (void)path; (void)offset; (void)size; (void)flags; (void)r1; (void)r2; return DISC_MAP_NO_BITMAP;
}

/* ---- Devices that are absent: mouse, microphone, voice chat ---- */
/* A mouse port opens but never reports a connected device. */
static ABI int32_t mouse_open(int32_t user,int32_t type,int32_t index,const void *param) { (void)user; (void)type; (void)index; (void)param; return new_id(); }
static ABI int32_t mouse_read(int32_t handle,unsigned char *data,int32_t count) {
    (void)handle;
    if (!data || count<1) return (int32_t)0x80DF0001;
    memset(data,0,40); return 1; /* timestamp 0, connected=false */
}
static ABI int32_t mouse_close(int32_t handle) { (void)handle; return 0; }
static ABI int32_t audio_in_open(void) { return AUDIO_IN_NOT_OPENED; }


static const RuntimeExport exports[]={
    {"sceUserServiceInitialize",user_initialize}, {"sceUserServiceTerminate",user_terminate},
    {"sceUserServiceGetInitialUser",user_initial}, {"sceUserServiceGetLoginUserIdList",user_list},
    {"sceUserServiceGetUserName",user_name}, {"sceUserServiceGetEvent",user_event},
    {"sceSystemServiceParamGetInt",system_param}, {"sceSystemServiceGetStatus",system_status},
    {"sceSystemServiceReceiveEvent",system_event}, {"sceSystemServiceHideSplashScreen",hide_splash},
    {"sceSystemServiceLaunchWebBrowser",launch_browser},
    {"sceSystemServiceGetDisplaySafeAreaInfo",safe_area}, {"sceSystemServiceDisableMusicPlayer",disable_music_player},
    {"sceNetInit",net_init}, {"sceNetTerm",net_term}, {"sceNetErrnoLoc",net_errno_loc},
    {"sceNetPoolCreate",net_pool_create}, {"sceNetPoolDestroy",net_pool_destroy},
    {"sceNetEpollCreate",net_epoll_create}, {"sceNetEpollDestroy",net_epoll_destroy},
    {"sceNetResolverCreate",net_resolver_create}, {"sceNetResolverDestroy",net_resolver_destroy},
    {"sceNetHtons",net_htons}, {"sceNetNtohs",net_ntohs}, {"sceNetHtonl",net_htonl}, {"sceNetNtohl",net_ntohl},
    {"sceNetInetPton",net_pton}, {"sceNetInetNtop",net_ntop},
    {"sceNetSocket",net_unreachable}, {"sceNetConnect",net_unreachable}, {"sceNetBind",net_unreachable},
    {"sceNetListen",net_unreachable}, {"sceNetAccept",net_unreachable}, {"sceNetSend",net_unreachable},
    {"sceNetSendto",net_unreachable}, {"sceNetRecv",net_unreachable}, {"sceNetRecvfrom",net_unreachable},
    {"sceNetSetsockopt",net_unreachable}, {"sceNetGetsockopt",net_unreachable},
    {"sceNetGetsockname",net_unreachable}, {"sceNetShutdown",net_unreachable},
    {"sceNetSocketClose",net_unreachable}, {"sceNetSocketAbort",net_unreachable},
    {"sceNetEpollControl",net_unreachable}, {"sceNetEpollWait",net_unreachable}, {"sceNetEpollAbort",net_unreachable},
    {"sceNetResolverStartNtoa",net_unreachable}, {"sceNetResolverStartAton",net_unreachable},
    {"sceNetCtlGetState",netctl_state}, {"sceNetCtlGetInfo",netctl_info},
    {"sceNetCtlRegisterCallback",netctl_register}, {"sceNetCtlCheckCallback",netctl_check},
    {"sceNetCtlUnregisterCallback",netctl_unregister}, {"sceNetCtlGetNatInfo",netctl_nat},
    {"sceSslInit",lib_init_id}, {"sceSslTerm",ok_void},
    {"sceHttpInit",lib_init_id}, {"sceHttpTerm",ok_void},
    {"sceHttpCreateTemplate",http_object}, {"sceHttpDeleteTemplate",ok_void},
    {"sceHttpCreateConnectionWithURL",http_object}, {"sceHttpCreateRequestWithURL",http_object},
    {"sceHttpSendRequest",http_fail}, {"sceHttpCreateEpoll",http_epoll},
    {"sceHttpSetNonblock",ok_void}, {"sceHttpSetConnectTimeOut",ok_void},
    {"sceHttpsEnableOption",ok_void}, {"sceHttpsDisableOption",ok_void},
    {"sceHttpAddRequestHeader",ok_void}, {"sceHttpSetRequestContentLength",ok_void},
    {"sceHttpDeleteConnection",ok_void}, {"sceHttpDeleteRequest",ok_void},
    {"sceHttpAbortWaitRequest",ok_void}, {"sceHttpDestroyEpoll",ok_void},
    {"sceHttpSetEpoll",ok_void}, {"sceHttpUnsetEpoll",ok_void}, {"sceHttpWaitRequest",http_wait},
    {"sceHttpGetStatusCode",http_fail}, {"sceHttpGetResponseContentLength",http_fail},
    {"sceHttpReadData",http_fail},
    {"sceNpGetState",np_state}, {"sceNpGetOnlineId",np_signed_out}, {"sceNpGetNpId",np_signed_out},
    {"sceNpRegisterStateCallback",np_register}, {"sceNpUnregisterStateCallback",ok_void},
    {"sceNpRegisterGamePresenceCallback",np_register_void}, {"sceNpRegisterPlusEventCallback",np_register},
    {"sceNpUnregisterPlusEventCallback",ok_void}, {"sceNpCheckCallback",ok_void},
    {"sceNpSetNpTitleId",ok_void}, {"sceNpNotifyPlusFeature",ok_void}, {"sceNpSetContentRestriction",ok_void},
    {"sceNpCreateAsyncRequest",np_request}, {"sceNpDeleteRequest",ok_void}, {"sceNpAbortRequest",ok_void},
    {"sceNpPollAsync",np_poll}, {"sceNpCheckNpAvailability",np_signed_out},
    {"sceNpGetParentalControlInfo",np_signed_out}, {"sceNpCheckPlus",np_signed_out},
    {"sceNpGetGamePresenceStatus",np_signed_out},
    {"sceNpCmpNpId",np_compare}, {"sceNpCmpOnlineId",np_compare},
    {"sceNpAuthCreateAsyncRequest",np_request}, {"sceNpAuthDeleteRequest",ok_void},
    {"sceNpAuthPollAsync",np_poll}, {"sceNpAuthGetAuthorizationCode",np_signed_out},
    {"sceNpLookupCreateTitleCtx",np_request}, {"sceNpLookupDeleteTitleCtx",ok_void},
    {"sceNpLookupCreateAsyncRequest",np_request_ctx}, {"sceNpLookupDeleteRequest",ok_void},
    {"sceNpLookupAbortRequest",ok_void}, {"sceNpLookupPollAsync",np_poll}, {"sceNpLookupNpId",np_signed_out},
    {"sceNpScoreCreateNpTitleCtx",np_request_ctx}, {"sceNpScoreDeleteNpTitleCtx",ok_void},
    {"sceNpScoreCreateRequest",np_request}, {"sceNpScoreDeleteRequest",ok_void}, {"sceNpScoreAbortRequest",ok_void},
    {"sceNpWebApiInitialize",lib_init_id}, {"sceNpWebApiTerminate",ok_void},
    {"sceNpWebApiCreateContext",np_signed_out},
    {"sceNpWebApiCreateRequest",np_signed_out}, {"sceNpWebApiSendRequest",np_signed_out},
    {"sceNpWebApiDeleteRequest",ok_void}, {"sceNpWebApiAbortRequest",ok_void},
    {"sceNpWebApiDeleteContext",ok_void}, {"sceNpWebApiReadData",np_signed_out},
    {"sceNpWebApiGetHttpStatusCode",np_signed_out}, {"sceNpWebApiGetHttpResponseHeaderValue",np_signed_out},
    {"sceNpWebApiGetHttpResponseHeaderValueLength",np_signed_out},
    {"sceNpWebApiCreatePushEventFilter",np_signed_out}, {"sceNpWebApiDeletePushEventFilter",ok_void},
    {"sceNpWebApiRegisterPushEventCallback",np_signed_out}, {"sceNpWebApiUnregisterPushEventCallback",ok_void},
    {"sceNpWebApiUtilityParseNpId",np_signed_out},
    {"sceNpMatching2ContextStart",np_signed_out}, {"sceNpMatching2ContextStop",ok_void},
    {"sceNpMatching2DestroyContext",ok_void},
    {"sceNpMatching2RegisterContextCallback",ok_void}, {"sceNpMatching2RegisterLobbyEventCallback",ok_void},
    {"sceNpMatching2RegisterRoomEventCallback",ok_void}, {"sceNpMatching2RegisterSignalingCallback",ok_void},
    {"sceNpMatching2SetDefaultRequestOptParam",ok_void},
    {"sceNpMatching2CreateJoinRoom",np_signed_out}, {"sceNpMatching2JoinRoom",np_signed_out},
    {"sceNpMatching2LeaveRoom",np_signed_out}, {"sceNpMatching2SearchRoom",np_signed_out},
    {"sceNpMatching2GetServerId",np_signed_out}, {"sceNpMatching2GetWorldInfoList",np_signed_out},
    {"sceNpMatching2GetLobbyInfoList",np_signed_out}, {"sceNpMatching2JoinLobby",np_signed_out},
    {"sceNpMatching2LeaveLobby",np_signed_out}, {"sceNpMatching2GrantRoomOwner",np_signed_out},
    {"sceNpMatching2KickoutRoomMember",np_signed_out}, {"sceNpMatching2SetRoomDataExternal",np_signed_out},
    {"sceNpMatching2SetRoomDataInternal",np_signed_out}, {"sceNpMatching2SetRoomMemberDataInternal",np_signed_out},
    {"sceNpMatching2SignalingGetConnectionStatus",np_signed_out}, {"sceNpMatching2SignalingGetPingInfo",np_signed_out},
    {"sceNpSignalingDeleteContext",ok_void}, {"sceNpSignalingActivateConnection",np_signed_out},
    {"sceNpSignalingDeactivateConnection",ok_void}, {"sceNpSignalingGetConnectionStatus",np_signed_out},
    {"sceNpScoreCensorComment",np_signed_out}, {"sceNpScoreSanitizeComment",np_signed_out},
    {"sceNpScoreGetBoardInfo",np_signed_out}, {"sceNpScoreGetGameData",np_signed_out},
    {"sceNpScoreGetRankingByNpIdPcId",np_signed_out}, {"sceNpScoreGetRankingByRange",np_signed_out},
    {"sceNpScoreRecordGameData",np_signed_out}, {"sceNpScoreRecordScore",np_signed_out},
    {"sceNpScoreSetPlayerCharacterId",ok_void},
    {"sceVoiceCreatePort",voice_port}, {"sceVoiceDeletePort",ok_void},
    {"sceVoiceConnectIPortToOPort",ok_void}, {"sceVoiceDisconnectIPortFromOPort",ok_void},
    {"sceVoiceStart",ok_void}, {"sceVoiceStop",ok_void}, {"sceVoiceGetPortInfo",voice_info},
    {"sceVoiceReadFromOPort",voice_read}, {"sceVoiceWriteToIPort",voice_write},
    {"sceAudioInInput",audio_in_open}, {"sceAudioInClose",audio_in_open},
    {"sceNpMatching2Initialize",ok_void}, {"sceNpMatching2Terminate",ok_void},
    {"sceNpMatching2CreateContext",np_signed_out},
    {"sceNpSignalingInitialize",ok_void}, {"sceNpSignalingTerminate",ok_void},
    {"sceNpSignalingCreateContext",np_signed_out},
    {"sceCommonDialogInitialize",common_init},
    {"sceMsgDialogInitialize",msg_init}, {"sceMsgDialogOpen",msg_open},
    {"sceMsgDialogUpdateStatus",msg_status}, {"sceMsgDialogTerminate",msg_term},
    {"sceMsgDialogClose",msg_close}, {"sceMsgDialogProgressBarSetValue",msg_progress},
    {"sceMsgDialogGetResult",msg_result}, {"sceMsgDialogGetStatus",msg_status},
    {"sceSaveDataDialogInitialize",save_init}, {"sceSaveDataDialogOpen",save_open},
    {"sceSaveDataDialogUpdateStatus",save_status}, {"sceSaveDataDialogTerminate",save_term},
    {"sceSaveDataDialogGetStatus",save_status}, {"sceSaveDataDialogClose",save_close},
    {"sceSaveDataDialogProgressBarSetValue",save_progress}, {"sceSaveDataDialogGetResult",save_result},
    {"sceSaveDataDialogIsReadyToDisplay",save_ready},
    {"sceNpProfileDialogInitialize",profile_init}, {"sceNpProfileDialogOpen",profile_open},
    {"sceNpProfileDialogUpdateStatus",profile_status}, {"sceNpProfileDialogTerminate",profile_term},
    {"sceNpProfileDialogGetResult",profile_result},
    {"sceNpCommerceDialogInitialize",commerce_init}, {"sceNpCommerceDialogOpen",commerce_open},
    {"sceNpCommerceDialogUpdateStatus",commerce_status}, {"sceNpCommerceDialogTerminate",commerce_term},
    {"sceImeDialogInit",ime_init}, {"sceImeDialogGetStatus",ime_status}, {"sceImeDialogGetResult",ime_result},
    {"sceImeDialogTerm",ime_term}, {"sceImeDialogAbort",ime_term},
    {"sceNpTrophyCreateContext",trophy_context}, {"sceNpTrophyCreateHandle",trophy_handle},
    {"sceNpTrophyRegisterContext",trophy_register}, {"sceNpTrophyUnlockTrophy",trophy_unlock},
    {"sceNpTrophyGetGameInfo",trophy_game_info}, {"sceNpTrophyGetTrophyInfo",trophy_info},
    {"sceNpTrophyGetTrophyUnlockState",trophy_unlock_state}, {"sceNpTrophyAbortHandle",trophy_release},
    {"sceNpTrophyDestroyHandle",trophy_release}, {"sceNpTrophyDestroyContext",trophy_release},
    {"scePlayGoInitialize",playgo_init}, {"scePlayGoOpen",playgo_open}, {"scePlayGoGetChunkId",playgo_chunk_ids},
    {"scePlayGoGetLocus",playgo_locus}, {"scePlayGoSetInstallSpeed",playgo_speed},
    {"scePlayGoGetInstallSpeed",playgo_get_speed}, {"scePlayGoGetProgress",playgo_progress},
    {"scePlayGoSetToDoList",playgo_todo}, {"scePlayGoClose",playgo_close}, {"scePlayGoTerminate",playgo_terminate},
    {"sceMouseInit",ok_void}, {"sceMouseOpen",mouse_open}, {"sceMouseRead",mouse_read}, {"sceMouseClose",mouse_close},
    {"sceAudioInOpen",audio_in_open},
    {"sceDiscMapIsRequestOnHDD",discmap_on_hdd}, {"sceDiscMap_8A828CAEE7EDD5E9",discmap_8a82},
    {"sceVoiceInit",ok_void}, {"sceVoiceEnd",ok_void},
};
uintptr_t runtime_services_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
