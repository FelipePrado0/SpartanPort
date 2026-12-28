/* System services contracts: dialogs (progress bars run until closed), PlayGo, trophies. */
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_services.c"
int spartanport_new_game_geared(void) { return 0; }
#include "../src/atomic_file.h"
#include <assert.h>
#include <fcntl.h>
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define test_mkdir(d) _mkdir(d)
#define test_rmdir(d) _rmdir(d)
#define test_getpid() _getpid()
#else
#include <sys/stat.h>
#include <unistd.h>
#define test_mkdir(d) mkdir(d, 0755)
#define test_rmdir(d) rmdir(d)
#define test_getpid() getpid()
#endif

uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) { (void)table; (void)count; (void)nid; return 0; }
int spartanportgpu_text_input_begin(const char *text, const char *prompt) { (void)text; (void)prompt; return 0; }
int spartanportgpu_text_input_poll(char *text, uint64_t size) { (void)text; (void)size; return 0; }
static int stub_menu_confirm_swap = 0;
int spartanportgpu_menu_confirm_swap(void) { return stub_menu_confirm_swap; }
void spartanportgpu_trophy_setup(const SpartanGpuTrophyLabels *labels, const SpartanGpuTrophyInfo *items,
                                int count, const volatile uint32_t *unlocked) {
    (void)labels; (void)items; (void)count; (void)unlocked;
}
static char mock_user_dir[512]="user";
const char *runtime_file_user_dir(void) { return mock_user_dir; }
static char last_toast_title[128], last_toast_detail[256];
void spartanportgpu_toast_trophy(int id, const char *title, const char *detail, const unsigned char *png, uint64_t png_size) {
    (void)id; (void)png; (void)png_size;
    if (title) snprintf(last_toast_title, sizeof(last_toast_title), "%s", title);
    else last_toast_title[0] = 0;
    if (detail) snprintf(last_toast_detail, sizeof(last_toast_detail), "%s", detail);
    else last_toast_detail[0] = 0;
}
static int preview_file_enabled, preview_file_reads, preview_file_closes;
static int64_t preview_file_result=8;
static const unsigned char preview_file_png[8]={137,80,78,71,13,10,26,10};
int64_t runtime_file_open(const char *path, int flags, int mode) {
    (void)mode; assert(flags==0);
    return preview_file_enabled && !strcmp(path,"/app0/EXEC/ICONS/SAVEDATA/SAVEPT18.PNG") ? 42 : -1;
}
int64_t runtime_file_read(int fd, void *buffer, uint64_t size) {
    assert(fd==42 && size>=sizeof(preview_file_png)); ++preview_file_reads;
    memcpy(buffer,preview_file_png,sizeof(preview_file_png)); return preview_file_result;
}
int64_t runtime_file_close(int fd) { assert(fd==42); ++preview_file_closes; return 0; }
static int choice_next=-1;
static int choice_count, choice_focus, choice_available=1, choice_begins;
static int photos_taken;
static char shown_photos[33][64];
static int preview_calls;
static uint64_t preview_size;
static unsigned char preview_bytes[8];
static char shown_title[3000], shown_items[33][3000], shown_names[600][32], shown_note[200];
static unsigned char save_param[RUNTIME_SAVE_PARAM_SIZE];
static int save_param_available;
void spartanportgpu_save_photo_take(void) { ++photos_taken; }
int runtime_savedata_photo(int32_t user, const char *dir, char *out, size_t size) {
    (void)user; snprintf(out,size,"%s/photo.jpg",dir); return 0;
}
static int choice_shown(const char *title, int count, int focus) {
    choice_count=count; choice_focus=focus; choice_next=-1; ++choice_begins;
    snprintf(shown_title,sizeof(shown_title),"%s",title);
    return choice_available && count>0;
}
int spartanportgpu_choice_begin(const char *title, const char *const *names, int count, int focus,
                                SpartanChoiceRow row, const char *note) {
    assert(count<=600);
    snprintf(shown_note,sizeof(shown_note),"%s",note);
    for (int i=0;i<count;++i) snprintf(shown_names[i],32,"%s",names[i]);
    for (int i=0;i<count && i<33;++i) {
        char icon[720];
        row(names[i],shown_items[i],sizeof(shown_items[i]),icon,sizeof(icon),shown_photos[i],sizeof(shown_photos[i]));
    }
    return choice_shown(title,count,focus);
}
int spartanportgpu_choice_poll(void) { return choice_next; }
int spartanportgpu_choice_confirm(const char *title, const char *const *items, int count, int focus,
                                 const unsigned char *png, uint64_t size, const char *caption, const char *unavailable) {
    assert(caption && *caption && unavailable && *unavailable);
    ++preview_calls; preview_size=size;
    memset(preview_bytes,0,sizeof(preview_bytes));
    if (png && size) memcpy(preview_bytes,png,size<sizeof(preview_bytes) ? (size_t)size : sizeof(preview_bytes));
    for (int i=0;i<count;++i) snprintf(shown_items[i],sizeof(shown_items[i]),"%s",items[i]);
    return choice_shown(title,count,focus);
}
int runtime_savedata_param(int32_t user, const char *dir, void *param) {
    (void)user; (void)dir;
    if (!save_param_available) return -1;
    memcpy(param,save_param,sizeof(save_param)); return 0;
}
int runtime_savedata_icon(int32_t user, const char *dir, char *out, size_t size) { (void)user; (void)dir; (void)out; (void)size; return -1; }
static struct {
    char dir[32];
    int64_t mtime;
} test_save_mtimes[16];
static int test_save_mtimes_count;
int64_t runtime_savedata_mtime(int32_t user, const char *dir) {
    (void)user;
    for (int i=0;i<test_save_mtimes_count;++i) {
        if (!strcmp(test_save_mtimes[i].dir,dir)) return test_save_mtimes[i].mtime;
    }
    return 0;
}
/* The saves on the disk: -1 leaves the names the game listed. */
static int disk_saves=-1;
int runtime_savedata_manuals(int32_t user, char (**names)[32]) {
    (void)user;
    if (disk_saves<0) return -1;
    char (*list)[32]=malloc(((size_t)disk_saves+1)*sizeof(*list)); assert(list);
    for (int i=0;i<disk_saves;++i) snprintf(list[i],32,"SD-%012d",(i*13)%disk_saves);
    *names=list; return disk_saves;
}

/* The save screen with `count` manual saves on the disk, the game holding 31 of them at the most. */
static void check_slots(int count, int saving) {
    char names[34][32]={{0}}, chosen[32];
    uint32_t listed=0, value;
    for (int i=0;i<count && i<31;++i) snprintf(names[listed++],32,"SD-%012d",count-1-i);
    if (!saving) strcpy(names[listed++],"AUTOSAVE"); /* the game takes it out of the list to save */
    struct { const char *title; const unsigned char *icon; uint64_t size; } fresh={"New",NULL,0};
    const void *fresh_ptr=saving ? &fresh : NULL;
    const char *names_ptr=names[0];
    unsigned char items[64]={0}, list[128]={0}, out[64]={0};
    unsigned char *items_ptr=items; char *chosen_ptr=chosen;
    memcpy(items+16,&names_ptr,8); memcpy(items+24,&listed,4); memcpy(items+32,&fresh_ptr,8);
    list[52]=1; list[56]=saving ? 1 : 2; memcpy(list+72,&items_ptr,8); memcpy(out+16,&chosen_ptr,8);
    disk_saves=count;
    assert(save_open(list)==0 && save_status()==DIALOG_RUNNING);
    const int shown=count<512 ? count : 512, first=saving && count<512;
    assert(choice_count==shown+(saving ? first : 1));
    assert(!first || !shown_names[0][0]);
    assert(!strstr(shown_note,"limit")==!(saving && count>=512));
    char hidden[32]; snprintf(hidden,sizeof(hidden),"not shown:\n%d",count-512);
    assert(!strstr(shown_note,"not shown")==(count<=512) && (count<=512 || strstr(shown_note,hidden)));
    int autosaves=0;
    for (int i=0;i<choice_count;++i) {
        autosaves+=!strcmp(shown_names[i],"AUTOSAVE");
        assert(strcmp(shown_names[i],"USERDATA"));
        for (int k=i+1;k<choice_count;++k) assert(strcmp(shown_names[i],shown_names[k]));
    }
    assert(autosaves==!saving);
    /* The last row's name comes back as it is on the disk (after the question, to save). */
    char last[32]; snprintf(last,sizeof(last),"%s",shown_names[choice_count-1]);
    choice_next=choice_count-1;
    if (saving && last[0]) { assert(save_status()==DIALOG_RUNNING); choice_next=0; }
    assert(save_status()==DIALOG_FINISHED && save_result(out)==0 && !strcmp(chosen,last));
    if (first) {
        assert(save_open(list)==0);
        choice_next=0;
        assert(save_status()==DIALOG_FINISHED && save_result(out)==0 && !chosen[0]);
        memcpy(&value,out+4,4); assert(value==0);
    }
    if (!choice_count) return;
    assert(save_open(list)==0);
    choice_next=-2;
    assert(save_status()==DIALOG_FINISHED && save_result(out)==0 && !chosen[0]);
    memcpy(&value,out+4,4); assert(value==SAVE_RESULT_CANCELED);
    disk_saves=-1;
}

/* ---- trophies.dat: what the disk holds is never lost (temporary folder only) ---- */
static char trophy_file[512], trophy_temp[520], trophy_damaged[520], trophy_link[520];
static void put_file(const char *path, const void *data, size_t size) {
    FILE *f=fopen(path,"wb"); assert(f && fwrite(data,1,size,f)==size && !fclose(f));
}
static size_t get_file(const char *path, void *data, size_t size) {
    memset(data,0xEE,size);
    FILE *f=fopen(path,"rb"); if (!f) return (size_t)-1;
    size_t n=fread(data,1,size,f); fclose(f); return n;
}
static int holds(const char *path, const uint32_t want[4]) {
    uint32_t got[5]; return get_file(path,got,sizeof(got))==16 && !memcmp(got,want,16);
}
static void restart_trophies(void) {
    trophy_ready=0; memset(trophy_flags,0,sizeof(trophy_flags)); trophy_load_once();
}
/* Another program keeps the file: nobody can read it (share 0), or it is only being read. */
#ifdef _WIN32
static HANDLE file_holder;
static void hold_file(DWORD share) { file_holder=CreateFileA(trophy_file,GENERIC_READ,share,NULL,OPEN_EXISTING,0,NULL); assert(file_holder!=INVALID_HANDLE_VALUE); }
static void make_unreadable(void) { hold_file(0); }
static void make_readable(void) { CloseHandle(file_holder); }
#define hard_link(from,to) (!CreateHardLinkA(to,from,NULL))
#define NULL_DEVICE "NUL"
#else
static void make_unreadable(void) { assert(!chmod(trophy_file,0)); }
static void make_readable(void) { assert(!chmod(trophy_file,0644)); }
#define hard_link(from,to) link(from,to)
#define NULL_DEVICE "/dev/null"
#endif
static void test_trophy_file(const char *folder) {
    const uint32_t old[4]={0x0000000Au,0x1u,0,0x80000000u};
    snprintf(trophy_file,sizeof(trophy_file),"%s/trophies.dat",folder);
    snprintf(trophy_temp,sizeof(trophy_temp),"%s.tmp",trophy_file);
    snprintf(trophy_damaged,sizeof(trophy_damaged),"%s.damaged",trophy_file);
    snprintf(trophy_link,sizeof(trophy_link),"%s.link",trophy_file);
    unsigned char bytes[32];

    /* The file is there but cannot be read: a new trophy must not replace the ones in it. */
    put_file(trophy_file,old,sizeof(old));
    make_unreadable();
    restart_trophies();
    make_readable();
    /* It was a passing lock: the next trophy call reads it again and keeps old and new. */
    assert(trophy_unlock(1,1,2,NULL)==0);
    uint32_t want[4]; memcpy(want,old,sizeof(want)); want[0]|=1u<<2;
    assert(holds(trophy_file,want));
    assert(trophy_unlock(1,1,3,NULL)==TROPHY_ALREADY_UNLOCKED);

    /* Still locked when the trophy comes: nothing is written, the trophy waits in memory. */
    put_file(trophy_file,old,sizeof(old));
    make_unreadable();
    restart_trophies();
    if (trophy_unread) { /* root reads anything */
        assert(trophy_unlock(1,1,2,NULL)==0);
        make_readable();
        assert(holds(trophy_file,old));
        make_unreadable();
        assert(trophy_unlock(1,1,4,NULL)==0);
        make_readable();
        uint32_t flags[4], count;
        assert(trophy_unlock_state(1,1,flags,&count)==0);
        want[0]|=1u<<4;
        assert(!memcmp(flags,want,16) && holds(trophy_file,want));
    } else make_readable();

    /* Cut short: the trophies it still has are kept, and so is the damaged file itself. */
    put_file(trophy_file,old,5);
    restart_trophies();
    assert(get_file(trophy_file,bytes,sizeof(bytes))==5); /* reading changes nothing */
    assert(trophy_unlock(1,1,2,NULL)==0);
    const uint32_t cut[4]={old[0]|1u<<2,old[1],0,0};
    assert(holds(trophy_file,cut));
    assert(get_file(trophy_damaged,bytes,sizeof(bytes))==5 && !memcmp(bytes,old,5));
    remove(trophy_damaged);
    put_file(trophy_file,"",0); /* what a crash during the old in-place write left */
    restart_trophies();
    assert(trophy_unlock(1,1,2,NULL)==0);
    const uint32_t only[4]={1u<<2,0,0,0};
    assert(holds(trophy_file,only));
    remove(trophy_damaged);

    /* The new file replaces the old one whole: the old bytes are never touched. */
    put_file(trophy_file,old,sizeof(old));
    assert(!hard_link(trophy_file,trophy_link));
    restart_trophies();
    assert(trophy_unlock(1,1,2,NULL)==0);
    want[0]=old[0]|1u<<2;
    assert(holds(trophy_file,want) && holds(trophy_link,old));
    remove(trophy_link);
    assert(get_file(trophy_temp,bytes,sizeof(bytes))==(size_t)-1);

    /* The temporary file cannot be made: the old file stays, and the next save has both trophies. */
    put_file(trophy_file,old,sizeof(old));
    test_mkdir(trophy_temp);
    restart_trophies();
    assert(trophy_unlock(1,1,2,NULL)==0);
    assert(holds(trophy_file,old));
    test_rmdir(trophy_temp);
    assert(trophy_unlock(1,1,4,NULL)==0);
    want[0]=old[0]|1u<<2|1u<<4;
    assert(holds(trophy_file,want));

    /* A crash between the write and the replace leaves a temporary file: it is not read, and is replaced. */
    put_file(trophy_temp,"half",4);
    restart_trophies();
    assert(trophy_flags[0]==want[0] && trophy_unlock(1,1,5,NULL)==0);
    want[0]|=1u<<5;
    assert(holds(trophy_file,want) && get_file(trophy_temp,bytes,sizeof(bytes))==(size_t)-1);

#ifdef _WIN32
    /* A program that reads the file without sharing its removal: Windows refuses the replace. */
    put_file(trophy_file,old,sizeof(old));
    restart_trophies();
    hold_file(FILE_SHARE_READ|FILE_SHARE_WRITE);
    assert(trophy_unlock(1,1,2,NULL)==0);
    assert(holds(trophy_file,old) && get_file(trophy_temp,bytes,sizeof(bytes))==(size_t)-1);
    make_readable();
    assert(trophy_unlock(1,1,4,NULL)==0);
    want[0]=old[0]|1u<<2|1u<<4;
    assert(holds(trophy_file,want));
#endif

    /* atomic_file: the writes fail (a full disk; here a descriptor that refuses them). */
    static AtomicFile out;
    put_file(trophy_file,old,sizeof(old));
    assert(!atomic_file_open(&out,trophy_file,"wb"));
    int refuses=open(NULL_DEVICE,O_RDONLY);
    assert(refuses>=0 && dup2(refuses,fileno(out.file))>=0);
    close(refuses);
    fputs("new",out.file);
    assert(atomic_file_commit(&out)==-1);
    assert(holds(trophy_file,old) && get_file(trophy_temp,bytes,sizeof(bytes))==(size_t)-1);
#ifndef _WIN32
    /* Permissions and links stay, a read-only file is refused. */
    struct stat st;
    assert(!chmod(trophy_file,0640) && !symlink(trophy_file,trophy_link));
    assert(!atomic_file_open(&out,trophy_link,"wb"));
    fwrite(want,1,16,out.file);
    assert(!atomic_file_commit(&out) && holds(trophy_file,want));
    assert(!lstat(trophy_link,&st) && S_ISLNK(st.st_mode));
    assert(!stat(trophy_file,&st) && (st.st_mode&07777)==0640);
    remove(trophy_link);
    assert(!chmod(trophy_file,0444));
    assert(geteuid()==0 || atomic_file_open(&out,trophy_file,"wb")==-1);
#else
    assert(SetFileAttributesA(trophy_file,FILE_ATTRIBUTE_READONLY) && atomic_file_open(&out,trophy_file,"wb")==-1);
    SetFileAttributesA(trophy_file,FILE_ATTRIBUTE_NORMAL);
#endif
    remove(trophy_file);
}

int main(void) {
#ifdef _WIN32
    _set_error_mode(_OUT_TO_STDERR);
#endif
    unsigned char param[128]={0}, result[64]={0}; /* the game zeroes the pointers it does not want */
    uint32_t value;

    /* MsgDialog: a user message finishes with OK; a progress bar runs until closed. */
    assert(msg_init()==0);
    memset(param+56,0,4); param[56]=1;
    assert(msg_open(param)==0 && msg_status()==DIALOG_FINISHED);
    assert(msg_result(result)==0);
    memcpy(&value,result+4,4); assert(value==1);
    param[56]=2;
    assert(msg_open(param)==0 && msg_status()==DIALOG_RUNNING);
    assert(msg_result(result)==DIALOG_NOT_FINISHED);
    assert(msg_progress(0,50)==0 && msg_progress(1,50)==DIALOG_PARAM_INVALID);
    assert(msg_close()==0 && msg_status()==DIALOG_FINISHED && msg_close()==DIALOG_NOT_RUNNING);
    assert(msg_progress(0,100)==DIALOG_NOT_RUNNING);
    assert(msg_result(NULL)==DIALOG_ARG_NULL);
    assert(msg_term()==0 && msg_open(NULL)==DIALOG_ARG_NULL);

    /* SaveDataDialog: mode at offset 52 (5 = progress bar); result after the mode field. */
    assert(save_init()==0 && save_ready()==1);
    param[52]=5;
    assert(save_open(param)==0 && save_status()==DIALOG_RUNNING && save_progress(0,10)==0);
    assert(save_close()==0 && save_result(result)==0);
    memcpy(&value,result+8,4); assert(value==0); /* closed by the game: no button */
    param[52]=2;
    assert(save_open(param)==0 && save_status()==DIALOG_FINISHED && save_result(result)==0);
    memcpy(&value,result+8,4); assert(value==1);
    assert(save_term()==0);

    /* Save list: the player's choice comes back as the save directory. */
    char names[2][32]={"SAVE0001","SAVE0002"}, chosen[32];
    unsigned char items[64]={0}, list[128]={0}, out[64]={0};
    const char *names_ptr=names[0]; uint32_t name_count=2;
    struct { const char *title; const unsigned char *icon; uint64_t size; } new_item={"New",NULL,0};
    const void *new_title=&new_item;
    memcpy(items+16,&names_ptr,8); memcpy(items+24,&name_count,4); memcpy(items+32,&new_title,8);
    unsigned char *items_ptr=items; char *chosen_ptr=chosen;
    list[52]=1; list[56]=2; memcpy(list+72,&items_ptr,8);
    memcpy(out+16,&chosen_ptr,8);
    assert(save_init()==0 && save_open(list)==0 && save_status()==DIALOG_RUNNING);
    assert(!photos_taken); /* loading photographs nothing */
    assert(!strcmp(shown_photos[0],"*") && !strcmp(shown_photos[2],"SAVE0002/photo.jpg"));
    choice_next=2; /* entries: New save, SAVE0001, SAVE0002 */
    assert(save_status()==DIALOG_FINISHED && save_result(out)==0 && !strcmp(chosen,"SAVE0002"));
    memcpy(&value,out+4,4); assert(value==0);
    memcpy(&value,out+8,4); assert(value==1);
    assert(save_open(list)==0);
    choice_next=0;
    assert(save_status()==DIALOG_FINISHED && save_result(out)==0 && chosen[0]==0); /* new save */
    assert(save_open(list)==0);
    choice_next=-2;
    assert(save_status()==DIALOG_FINISHED && save_result(out)==0);
    memcpy(&value,out+4,4); assert(value==SAVE_RESULT_CANCELED);

    /* SPARTAN_LOAD_SAVE (perf harness only): the Load list picks that save without opening; an
     * unknown name, a save list or no variable opens the list as before. */
#ifdef _WIN32
#define test_setenv(k, v) _putenv_s(k, v)
#else
#define test_setenv(k, v) ((v)[0] ? setenv(k, v, 1) : unsetenv(k))
#endif
    list[56]=2; /* load */
    test_setenv("SPARTAN_LOAD_SAVE","SAVE0002");
    int begins=choice_begins;
    assert(save_open(list)==0 && save_status()==DIALOG_FINISHED && choice_begins==begins);
    assert(save_result(out)==0 && !strcmp(chosen,"SAVE0002"));
    test_setenv("SPARTAN_LOAD_SAVE","NOSUCHSAVE");
    assert(save_open(list)==0 && save_status()==DIALOG_RUNNING && choice_begins==begins+1);
    choice_next=-2;
    assert(save_status()==DIALOG_FINISHED);
    test_setenv("SPARTAN_LOAD_SAVE","SAVE0001");
    list[56]=1; /* save: never picked */
    assert(save_open(list)==0 && save_status()==DIALOG_RUNNING && choice_begins==begins+2);
    choice_next=-2;
    assert(save_status()==DIALOG_FINISHED);
    test_setenv("SPARTAN_LOAD_SAVE","");
    list[56]=2;
    assert(save_open(list)==0 && save_status()==DIALOG_RUNNING && choice_begins==begins+3);
    choice_next=-2;
    assert(save_status()==DIALOG_FINISHED);
    list[56]=2;

    /* Overwriting must not return a slot until the second, explicit confirmation. */
    list[56]=1;
    photos_taken=0;
    assert(save_open(list)==0 && photos_taken==1);
    choice_next=2;
    assert(save_status()==DIALOG_RUNNING);
    assert(save_result(out)==DIALOG_NOT_FINISHED);
    assert(choice_count==2 && choice_focus==1 && !strcmp(shown_items[1],"Cancel"));
    assert(preview_calls==1 && preview_size==0);
    assert(!strstr(shown_title,"SAVE0002"));
    choice_next=0;
    assert(save_status()==DIALOG_FINISHED && save_result(out)==0 && !strcmp(chosen,"SAVE0002"));

    /* Both the Cancel option and Back return to the same slot without finishing. */
    for (int cancel=1;cancel>=-2;cancel-=3) {
        assert(save_open(list)==0);
        choice_next=2; assert(save_status()==DIALOG_RUNNING);
        choice_next=cancel; assert(save_status()==DIALOG_RUNNING);
        assert(choice_count==3 && choice_focus==2);
        choice_next=-2;
        assert(save_status()==DIALOG_FINISHED && save_result(out)==0);
        memcpy(&value,out+4,4); assert(value==SAVE_RESULT_CANCELED);
    }

    /* A new slot and a non-list progress dialog keep their existing behavior. */
    assert(save_open(list)==0);
    choice_next=0;
    assert(save_status()==DIALOG_FINISHED && save_result(out)==0 && !chosen[0]);
    list[52]=5;
    assert(save_open(list)==0 && save_status()==DIALOG_RUNNING);
    assert(save_close()==0 && save_status()==DIALOG_FINISHED);
    list[52]=1;

    /* No New save row: entry zero is an existing slot and still needs confirmation. */
    memset(items+32,0,8);
    assert(save_open(list)==0);
    choice_next=0; assert(save_status()==DIALOG_RUNNING);
    choice_next=0;
    assert(save_status()==DIALOG_FINISHED && save_result(out)==0 && !strcmp(chosen,"SAVE0001"));
    memcpy(items+32,&new_title,8);

    /* A failed confirmation window must never grant permission to overwrite. */
    assert(save_open(list)==0);
    choice_available=0; choice_next=1;
    assert(save_status()==DIALOG_FINISHED && save_result(out)==0);
    memcpy(&value,out+4,4); assert(value==SAVE_RESULT_CANCELED);
    choice_available=1;

    /* The new item's image is copied at open, never taken from the destination slot. */
    const unsigned char signature[8]={137,80,78,71,13,10,26,10};
    unsigned char supplied[8]; memcpy(supplied,signature,sizeof(supplied));
    new_item.icon=supplied; new_item.size=sizeof(supplied);
    assert(save_open(list)==0);
    memset(supplied,0,sizeof(supplied));
    choice_next=2; assert(save_status()==DIALOG_RUNNING);
    assert(preview_size==sizeof(signature) && !memcmp(preview_bytes,signature,sizeof(signature)));
    choice_next=1; assert(save_status()==DIALOG_RUNNING);
    choice_next=2; assert(save_status()==DIALOG_RUNNING);
    assert(preview_size==sizeof(signature) && !memcmp(preview_bytes,signature,sizeof(signature)));
    choice_next=1; assert(save_status()==DIALOG_RUNNING);
    choice_next=-2; assert(save_status()==DIALOG_FINISHED);
    new_item.size=UINT64_MAX;
    assert(save_open(list)==0);
    choice_next=2; assert(save_status()==DIALOG_RUNNING && preview_size==0);
    choice_next=1; assert(save_status()==DIALOG_RUNNING);
    choice_next=-2; assert(save_status()==DIALOG_FINISHED);
    new_item.icon=NULL; new_item.size=0;

    /* Full lists have no newItem: use the same pending SAVEPT PNG as the game. */
    memset(items+32,0,8);
    char pending_icon[128]="/app0/EXEC/ICONS/SAVEDATA/SAVEPT18.PNG";
    runtime_savedata_preview_path(pending_icon); preview_file_enabled=1;
    assert(save_open(list)==0);
    choice_next=1; assert(save_status()==DIALOG_RUNNING);
    assert(preview_size==8 && !memcmp(preview_bytes,signature,sizeof(signature)));
    assert(preview_file_reads==1 && preview_file_closes==1);
    choice_next=1; assert(save_status()==DIALOG_RUNNING);
    choice_next=-2; assert(save_status()==DIALOG_FINISHED);
    for (int64_t result=-1;result<=4194305;result+=4194306) {
        preview_file_result=result;
        assert(save_open(list)==0);
        choice_next=1; assert(save_status()==DIALOG_RUNNING && preview_size==0);
        choice_next=1; assert(save_status()==DIALOG_RUNNING);
        choice_next=-2; assert(save_status()==DIALOG_FINISHED);
    }
    int reads_before=preview_file_reads;
    strcpy(pending_icon,"/app0/EXEC/ICONS/SAVEDATA/../SAVEPT18.PNG");
    assert(save_open(list)==0 && preview_file_reads==reads_before);
    memset(pending_icon,'X',sizeof(pending_icon));
    assert(save_open(list)==0 && preview_file_reads==reads_before);
    runtime_savedata_preview_path(NULL); preview_file_enabled=0;
    memcpy(items+32,&new_title,8);

    /* The saved difficulty and elapsed time appear in list rows and confirmation. */
    save_param_available=1;
    strcpy((char *)save_param,"SpartanPort");
    strcpy((char *)save_param+128,"Reino de Hades");
    strcpy((char *)save_param+256,"Dificuldade: Espartano (F\xe1" "cil)\nTempo de jogo: 25:47:01");
    int64_t timestamp=1720000000; memcpy(save_param+1288,&timestamp,8);
    assert(save_open(list)==0);
    assert(strstr(shown_items[1],"Reino de Hades"));
    assert(strstr(shown_items[1],"F\xc3\xa1" "cil") && strstr(shown_items[1],"25:47:01"));
    choice_next=1; assert(save_status()==DIALOG_RUNNING);
    assert(strstr(shown_title,"25:47:01") && strstr(shown_title,"Reino de Hades"));
    assert(!strstr(shown_title,"SpartanPort") && !strstr(shown_title,"SAVE0001"));
    choice_next=0; assert(save_status()==DIALOG_FINISHED);

    /* Valid UTF-8 stays intact; absent and unterminated metadata are bounded. */
    strcpy((char *)save_param+256,"Difficulty: Ol\xc3\xadmpico\nPlay time: 0:02:03");
    assert(save_open(list)==0 && strstr(shown_items[1],"Ol\xc3\xadmpico"));
    memset(save_param+256,0,1024);
    assert(save_open(list)==0 && strstr(shown_items[1],"unavailable"));
    memset(save_param,'X',sizeof(save_param));
    assert(save_open(list)==0 && strlen(shown_items[1])<sizeof(shown_items[1])-1);
    save_param_available=0;
    assert(save_open(list)==0 && strstr(shown_items[1],"SAVE0001") && strstr(shown_items[1],"unavailable"));
    assert(save_term()==0);

    /* Up to 512 manual saves, whatever the game's own list holds. */
    assert(save_init()==0);
    const int slot_counts[]={0,1,31,32,33,34,100,511,512,513,550};
    for (size_t i=0;i<sizeof(slot_counts)/sizeof(*slot_counts);++i)
        for (int saving=0;saving<2;++saving) check_slots(slot_counts[i],saving);
    /* A picked save far down the list, for the perf harness. */
    disk_saves=500; list[56]=2; memset(items+32,0,8);
    test_setenv("SPARTAN_LOAD_SAVE","SD-000000000450");
    assert(save_open(list)==0 && save_status()==DIALOG_FINISHED && save_result(out)==0 && !strcmp(chosen,"SD-000000000450"));
    test_setenv("SPARTAN_LOAD_SAVE","");
    /* Any other list, such as the one to delete, keeps the game's names. */
    list[56]=3;
    assert(save_open(list)==0 && save_status()==DIALOG_RUNNING && choice_count==2);
    choice_next=-2; assert(save_status()==DIALOG_FINISHED);
    disk_saves=-1; list[56]=2; memcpy(items+32,&new_title,8);
    assert(save_term()==0);

    /* ---- Issue #994: Save list ordering (newest first, overwriting, autosave, PR #938 compatibility) ---- */
    assert(save_init()==0);
    char sort_names[3][32]={"SAVE0001","SAVE0002","SAVE0003"};
    const char *sort_names_ptr=sort_names[0];
    uint32_t sort_count=3;
    unsigned char sort_items[64]={0}, sort_list[128]={0};
    memcpy(sort_items+16,&sort_names_ptr,8);
    memcpy(sort_items+24,&sort_count,4);
    unsigned char *sort_items_ptr=sort_items;
    sort_list[52]=1; /* mode 1: list */
    sort_list[56]=2; /* type 2: Load game */
    memcpy(sort_list+72,&sort_items_ptr,8);

    /* 1. Initial save ordering: newest first. */
    test_save_mtimes_count=3;
    strcpy(test_save_mtimes[0].dir,"SAVE0001"); test_save_mtimes[0].mtime=100;
    strcpy(test_save_mtimes[1].dir,"SAVE0002"); test_save_mtimes[1].mtime=300; /* newest */
    strcpy(test_save_mtimes[2].dir,"SAVE0003"); test_save_mtimes[2].mtime=200;
    assert(save_open(sort_list)==0 && save_status()==DIALOG_RUNNING);
    assert(choice_count==3);
    assert(choice_focus==0);
    assert(strstr(shown_items[0],"SAVE0002")!=NULL);
    assert(strstr(shown_items[1],"SAVE0003")!=NULL);
    assert(strstr(shown_items[2],"SAVE0001")!=NULL);

    /* 2. Correct slot loaded after reordering. */
    choice_next=0; /* pick top save (SAVE0002) */
    assert(save_status()==DIALOG_FINISHED && save_result(out)==0);
    assert(!strcmp(chosen,"SAVE0002"));

    assert(save_open(sort_list)==0);
    choice_next=1; /* pick second save (SAVE0003) */
    assert(save_status()==DIALOG_FINISHED && save_result(out)==0);
    assert(!strcmp(chosen,"SAVE0003"));

    assert(save_open(sort_list)==0);
    choice_next=2; /* pick third save (SAVE0001) */
    assert(save_status()==DIALOG_FINISHED && save_result(out)==0);
    assert(!strcmp(chosen,"SAVE0001"));

    /* 3. Overwriting an older slot moves it to the top on list refresh. */
    test_save_mtimes[0].mtime=400; /* SAVE0001 overwritten, now newest */
    assert(save_open(sort_list)==0);
    assert(strstr(shown_items[0],"SAVE0001")!=NULL);
    assert(strstr(shown_items[1],"SAVE0002")!=NULL);
    assert(strstr(shown_items[2],"SAVE0003")!=NULL);
    choice_next=0; assert(save_status()==DIALOG_FINISHED && save_result(out)==0);
    assert(!strcmp(chosen,"SAVE0001"));

    /* 4. Identical timestamps: deterministic alphabetical tie-breaking. */
    test_save_mtimes[0].mtime=200;
    test_save_mtimes[1].mtime=500;
    test_save_mtimes[2].mtime=500; /* SAVE0002 and SAVE0003 tie at 500 */
    assert(save_open(sort_list)==0);
    assert(strstr(shown_items[0],"SAVE0002")!=NULL);
    assert(strstr(shown_items[1],"SAVE0003")!=NULL);
    assert(strstr(shown_items[2],"SAVE0001")!=NULL);
    choice_next=-2; assert(save_status()==DIALOG_FINISHED);

    /* 5. Missing / invalid timestamps placed at the bottom, sorted by name. */
    test_save_mtimes[0].mtime=0;   /* missing */
    test_save_mtimes[1].mtime=250; /* valid */
    test_save_mtimes[2].mtime=-1;  /* invalid */
    assert(save_open(sort_list)==0);
    assert(strstr(shown_items[0],"SAVE0002")!=NULL);
    assert(strstr(shown_items[1],"SAVE0001")!=NULL);
    assert(strstr(shown_items[2],"SAVE0003")!=NULL);
    choice_next=-2; assert(save_status()==DIALOG_FINISHED);

    /* 5b. All missing or negative timestamps (0, -10, -100): all treated as invalid category, sorted by name. */
    test_save_mtimes[0].mtime=-100;
    test_save_mtimes[1].mtime=-10;
    test_save_mtimes[2].mtime=0;
    assert(save_open(sort_list)==0);
    assert(strstr(shown_items[0],"SAVE0001")!=NULL);
    assert(strstr(shown_items[1],"SAVE0002")!=NULL);
    assert(strstr(shown_items[2],"SAVE0003")!=NULL);
    choice_next=-2; assert(save_status()==DIALOG_FINISHED);

    /* 5c. Negative (-50) vs zero (0) vs valid (100): valid first, invalid tie-break by name. */
    test_save_mtimes[0].mtime=-50;  /* SAVE0001 */
    test_save_mtimes[1].mtime=100;  /* SAVE0002 (valid) */
    test_save_mtimes[2].mtime=0;    /* SAVE0003 */
    assert(save_open(sort_list)==0);
    assert(strstr(shown_items[0],"SAVE0002")!=NULL);
    assert(strstr(shown_items[1],"SAVE0001")!=NULL);
    assert(strstr(shown_items[2],"SAVE0003")!=NULL);
    choice_next=-2; assert(save_status()==DIALOG_FINISHED);

    /* 5d. Date display in save_label matches save_mtime. */
    save_param_available=1;
    test_save_mtimes[0].mtime=1720000000; /* 2024-07-03 */
    assert(save_open(sort_list)==0);
    assert(strstr(shown_items[1],"03/07/2024")!=NULL);
    choice_next=-2; assert(save_status()==DIALOG_FINISHED);
    save_param_available=0;

    /* 6. Autosave positioning and selection. */
    strcpy(sort_names[0],"AUTOSAVE");
    strcpy(sort_names[1],"SAVE0001");
    strcpy(sort_names[2],"SAVE0002");
    /* 6a. AUTOSAVE is newest: appears at top. */
    strcpy(test_save_mtimes[0].dir,"AUTOSAVE"); test_save_mtimes[0].mtime=600;
    strcpy(test_save_mtimes[1].dir,"SAVE0001"); test_save_mtimes[1].mtime=500;
    strcpy(test_save_mtimes[2].dir,"SAVE0002"); test_save_mtimes[2].mtime=400;
    assert(save_open(sort_list)==0);
    assert(strstr(shown_items[0],"AUTOSAVE")!=NULL);
    assert(strstr(shown_items[1],"SAVE0001")!=NULL);
    assert(strstr(shown_items[2],"SAVE0002")!=NULL);
    choice_next=0; assert(save_status()==DIALOG_FINISHED && save_result(out)==0);
    assert(!strcmp(chosen,"AUTOSAVE"));

    /* 6b. Manual save newer than AUTOSAVE: manual save at top, AUTOSAVE second. */
    test_save_mtimes[1].mtime=700; /* SAVE0001 is newer than AUTOSAVE */
    assert(save_open(sort_list)==0);
    assert(strstr(shown_items[0],"SAVE0001")!=NULL);
    assert(strstr(shown_items[1],"AUTOSAVE")!=NULL);
    assert(strstr(shown_items[2],"SAVE0002")!=NULL);
    choice_next=0; assert(save_status()==DIALOG_FINISHED && save_result(out)==0);
    assert(!strcmp(chosen,"SAVE0001"));
    assert(save_open(sort_list)==0);
    choice_next=1; assert(save_status()==DIALOG_FINISHED && save_result(out)==0);
    assert(!strcmp(chosen,"AUTOSAVE"));

    /* 7. Save/delete navigation consistency. */
    /* 7a. Save mode (type 1) with new_item: row 0 is 'New save', followed by sorted saves. */
    sort_list[56]=1; /* type 1: Save game */
    memcpy(sort_items+32,&new_title,8);
    assert(save_open(sort_list)==0);
    assert(choice_count==4);
    assert(choice_focus==0);
    assert(strstr(shown_items[0],"New")!=NULL || strstr(shown_items[0],"Novo")!=NULL);
    assert(strstr(shown_items[1],"SAVE0001")!=NULL);
    assert(strstr(shown_items[2],"AUTOSAVE")!=NULL);
    assert(strstr(shown_items[3],"SAVE0002")!=NULL);
    /* Selecting 'New save' (row 0) produces empty name. */
    choice_next=0; assert(save_status()==DIALOG_FINISHED && save_result(out)==0);
    assert(chosen[0]=='\0');
    /* Selecting an existing save (row 1: SAVE0001) triggers overwrite confirmation. */
    assert(save_open(sort_list)==0);
    choice_next=1; assert(save_status()==DIALOG_RUNNING); /* prompt displayed */
    choice_next=1; assert(save_status()==DIALOG_RUNNING); /* cancel overwrite */
    assert(choice_focus==1); /* cursor preserved on row 1 */
    choice_next=1; assert(save_status()==DIALOG_RUNNING); /* prompt displayed again */
    choice_next=0; assert(save_status()==DIALOG_FINISHED && save_result(out)==0); /* confirm overwrite */
    assert(!strcmp(chosen,"SAVE0001"));

    /* 7b. Save mode without new_item (all slots full): existing saves start at row 0. */
    memset(sort_items+32,0,8);
    assert(save_open(sort_list)==0);
    assert(choice_count==3);
    assert(strstr(shown_items[0],"SAVE0001")!=NULL);
    choice_next=-2; assert(save_status()==DIALOG_FINISHED);

    /* 7c. Delete mode (type 3): existing saves start at row 0 sorted newest first. */
    sort_list[56]=3; /* type 3: Delete save */
    assert(save_open(sort_list)==0);
    assert(choice_count==3);
    assert(strstr(shown_items[0],"SAVE0001")!=NULL);
    assert(strstr(shown_items[1],"AUTOSAVE")!=NULL);
    assert(strstr(shown_items[2],"SAVE0002")!=NULL);
    choice_next=0; assert(save_status()==DIALOG_FINISHED && save_result(out)==0);
    assert(!strcmp(chosen,"SAVE0001"));

    /* 8. Compatibility with PR #938: focus calculation on sorted lists. */
    /* When PR #938 is applied, Load mode focuses AUTOSAVE if present; otherwise the newest save (index 0). */
    sort_list[56]=2; /* type 2: Load game */
    int focus_pr938=0;
    int has_new=(sort_items[32]!=0);
    for (int i=0;i<3;++i) {
        if (!strcmp(save_dialog.dirs[i],"AUTOSAVE")) { focus_pr938=i+has_new; break; }
    }
    assert(focus_pr938==1); /* AUTOSAVE is at index 1 because SAVE0001 is newer */
    /* When AUTOSAVE is absent, focus defaults to index 0 (newest save). */
    strcpy(sort_names[0],"SAVE0003");
    test_save_mtimes[0].dir[0]='X'; /* invalidate AUTOSAVE */
    assert(save_open(sort_list)==0);
    focus_pr938=0;
    for (int i=0;i<3;++i) {
        if (!strcmp(save_dialog.dirs[i],"AUTOSAVE")) { focus_pr938=i+has_new; break; }
    }
    assert(focus_pr938==0); /* newest save is at index 0 */
    choice_next=-2; assert(save_status()==DIALOG_FINISHED);
    assert(save_term()==0);
    test_save_mtimes_count=0;

    /* PlayGo: installed, full speed, progress never divides by zero. */
    int32_t handle=0; uint64_t progress[2]; int32_t speed; uint16_t chunk=0;
    assert(playgo_init(NULL)==0 && playgo_open(&handle,NULL)==0);
    assert(playgo_get_speed(handle,&speed)==0 && speed==2);
    assert(playgo_progress(handle,&chunk,1,progress)==0 && progress[0]==progress[1] && progress[1]);
    assert(playgo_progress(handle,&chunk,0,progress)==PLAYGO_BAD_SIZE);
    assert(playgo_todo(handle,&chunk,1)==0 && playgo_todo(handle,NULL,1)==PLAYGO_BAD_POINTER);
    assert(playgo_close(handle)==0 && playgo_close(handle)==PLAYGO_BAD_HANDLE && playgo_terminate()==0);

    /* Trophies: nothing unlocked. */
    uint32_t flags[4]={~0u,~0u,~0u,~0u}, count=7;
    assert(trophy_unlock_state(1,1,flags,&count)==0 && !flags[0] && !flags[3] && count==0);
    assert(trophy_unlock_state(1,1,NULL,&count)==TROPHY_INVALID && trophy_release(0)==TROPHY_INVALID);

    /* Trophies: directory resolution, text loading, unlock notifications and persistence across restart. */
    assert(!strcmp(trophy_dir(),"user"));
    const char *tmp=getenv("TMPDIR");
    if (!tmp || !tmp[0]) tmp=getenv("TEMP");
    if (!tmp || !tmp[0]) tmp=getenv("TMP");
    if (!tmp || !tmp[0]) tmp="/tmp";

    char test_user[256], test_txt[512], test_dat[512];
    snprintf(test_user,sizeof(test_user),"%s/spartanport_test_user_%d",tmp,(int)test_getpid());
    snprintf(test_txt,sizeof(test_txt),"%s/trophy_texts.txt",test_user);
    snprintf(test_dat,sizeof(test_dat),"%s/trophies.dat",test_user);

    snprintf(mock_user_dir,sizeof(mock_user_dir),"%s",test_user);
    assert(!strcmp(trophy_dir(),test_user));
#ifdef _WIN32
    _putenv("SPARTAN_USER_DIR=out/test_trophy_env");
#else
    setenv("SPARTAN_USER_DIR","out/test_trophy_env",1);
#endif
    assert(!strcmp(trophy_dir(),"out/test_trophy_env"));
#ifdef _WIN32
    _putenv("SPARTAN_USER_DIR=");
#else
    unsetenv("SPARTAN_USER_DIR");
#endif
    assert(!strcmp(trophy_dir(),test_user));

    /* Clean up any leftovers before setup */
    remove(test_dat);
    remove(test_txt);
    test_rmdir(test_user);

    /* Set up isolated test user dir with custom trophy texts */
    test_mkdir(test_user);
    FILE *ft=fopen(test_txt,"wb");
    assert(ft!=NULL);
    fputs("@heading=Custom Trophies\n"
          "0=King of the Hill | Unlock all trophies\n"
          "1=Releasing the Floodgates | Kill Poseidon\n",ft);
    fclose(ft);
    remove(test_dat);

    /* Reset in-memory trophy state and load from mock_user_dir */
    trophy_ready=0;
    memset(trophy_flags,0,sizeof(trophy_flags));
    memset(trophy_names,0,sizeof(trophy_names));
    memset(trophy_details,0,sizeof(trophy_details));
    trophy_load_once();

    /* Verified: names are resolved from mock_user_dir/trophy_texts.txt */
    assert(!strcmp(trophy_names[0],"King of the Hill"));
    assert(!strcmp(trophy_names[1],"Releasing the Floodgates"));
    assert(!strcmp(trophy_details[1],"Kill Poseidon"));

    /* Verified: unlocking trophy 1 shows decoded name in notification and persists to disk */
    last_toast_title[0]=0;
    assert(trophy_unlock(1,1,1,NULL)==0);
    assert(!strcmp(last_toast_title,"Releasing the Floodgates"));
    assert(!strcmp(last_toast_detail,"Kill Poseidon"));
    assert((trophy_flags[0]&(1u<<1))!=0);

    /* Verified: persistence across application restart */
    trophy_ready=0;
    memset(trophy_flags,0,sizeof(trophy_flags));
    trophy_load_once();
    assert((trophy_flags[0]&(1u<<1))!=0);

    test_trophy_file(test_user);

    /* Clean up test files */
    remove(test_dat);
    remove(test_txt);
    test_rmdir(test_user);
    snprintf(mock_user_dir,sizeof(mock_user_dir),"user");
    /* Trophy texts: every label key, the new ones of the list's order and rarity included, lands in its
     * SpartanGpuTrophyLabels field (the struct is one pointer per key, in the keys' order). */
    {
        FILE *texts=fopen("trophy_texts.txt","wb");
        assert(texts);
        fputs("\xEF\xBB\xBF# comment\n@heading=Trof\xC3\xA9us\n@rarity={}% dos jogadores\n@ultra_rare=Ultrarraro\n"
              "@hint_notifications=L1/R1: trof\xC3\xA9us\n@unknown=x\n3=Sr. M\xC3\xA3o | Ache a sala\n",texts);
        fclose(texts);
#ifdef _WIN32
        _putenv("SPARTAN_USER_DIR=.");
#else
        setenv("SPARTAN_USER_DIR",".",1);
#endif
        memset(trophy_label,0,sizeof(trophy_label)); /* not what an earlier load left (a user/ folder here) */
        trophy_load_names();
        const char *label_texts[TROPHY_LABELS];
        for (int k=0;k<TROPHY_LABELS;k++) label_texts[k]=trophy_label[k][0] ? trophy_label[k] : 0;
        SpartanGpuTrophyLabels labels;
        memcpy(&labels,label_texts,sizeof(labels));
        assert(!strcmp(labels.heading,"Trof\xC3\xA9us") && !strcmp(labels.rarity,"{}% dos jogadores"));
        assert(!strcmp(labels.ultra_rare,"Ultrarraro") && !strcmp(labels.hint_notifications,"L1/R1: trof\xC3\xA9us"));
        assert(!labels.notice && !labels.order_list && !labels.common);
        assert(!strcmp(trophy_names[3],"Sr. M\xC3\xA3o") && !strcmp(trophy_details[3],"Ache a sala"));
        remove("trophy_texts.txt");
#ifdef _WIN32
        _putenv("SPARTAN_USER_DIR=");
#else
        unsetenv("SPARTAN_USER_DIR");
#endif
    }

    float ratio=0; assert(safe_area(&ratio)==0 && ratio==1.0f && safe_area(NULL)==SYSTEM_PARAMETER);

    /* System parameter 1: language ID from SPARTAN_LANGUAGE (default 1 = English US, 16 = Polish) */
    int32_t lang=0;
    assert(system_param(1,&lang)==0 && lang==1);
#ifdef _WIN32
    _putenv("SPARTAN_LANGUAGE=16");
#else
    setenv("SPARTAN_LANGUAGE","16",1);
#endif
    assert(system_param(1,&lang)==0 && lang==16);
#ifdef _WIN32
    _putenv("SPARTAN_LANGUAGE=");
#else
    unsetenv("SPARTAN_LANGUAGE");
#endif
    assert(system_param(1,&lang)==0 && lang==1);

    /* System parameter 1000: enter button assignment (default 1 = Cross, 0 = Circle) */
    int32_t enter_btn=0;
    assert(system_param(1000,&enter_btn)==0 && enter_btn==1);
#ifdef _WIN32
    _putenv("SPARTAN_MENU_CONFIRM_SWAP=1");
#else
    setenv("SPARTAN_MENU_CONFIRM_SWAP","1",1);
#endif
    assert(system_param(1000,&enter_btn)==0 && enter_btn==0);
#ifdef _WIN32
    _putenv("SPARTAN_MENU_CONFIRM_SWAP=0");
#else
    setenv("SPARTAN_MENU_CONFIRM_SWAP","0",1);
#endif
    assert(system_param(1000,&enter_btn)==0 && enter_btn==1);
#ifdef _WIN32
    _putenv("SPARTAN_MENU_CONFIRM_SWAP=");
    _putenv("SPARTAN_MENU_CONFIRM=circle");
#else
    unsetenv("SPARTAN_MENU_CONFIRM_SWAP");
    setenv("SPARTAN_MENU_CONFIRM","circle",1);
#endif
    assert(system_param(1000,&enter_btn)==0 && enter_btn==0);
#ifdef _WIN32
    _putenv("SPARTAN_MENU_CONFIRM=");
    _putenv("SPARTAN_MENU_CONFIRM_SWAP=");
#else
    unsetenv("SPARTAN_MENU_CONFIRM");
    unsetenv("SPARTAN_MENU_CONFIRM_SWAP");
#endif
    assert(system_param(1000,&enter_btn)==0 && enter_btn==1);
    /* Conflicting environment variables: primary SPARTAN_MENU_CONFIRM_SWAP overrides alias SPARTAN_MENU_CONFIRM */
#ifdef _WIN32
    _putenv("SPARTAN_MENU_CONFIRM_SWAP=0");
    _putenv("SPARTAN_MENU_CONFIRM=circle");
#else
    setenv("SPARTAN_MENU_CONFIRM_SWAP","0",1);
    setenv("SPARTAN_MENU_CONFIRM","circle",1);
#endif
    assert(system_param(1000,&enter_btn)==0 && enter_btn==1); /* Primary 0 wins (Cross) */

#ifdef _WIN32
    _putenv("SPARTAN_MENU_CONFIRM_SWAP=1");
    _putenv("SPARTAN_MENU_CONFIRM=cross");
#else
    setenv("SPARTAN_MENU_CONFIRM_SWAP","1",1);
    setenv("SPARTAN_MENU_CONFIRM","cross",1);
#endif
    assert(system_param(1000,&enter_btn)==0 && enter_btn==0); /* Primary 1 wins (Circle) */

#ifdef _WIN32
    _putenv("SPARTAN_MENU_CONFIRM_SWAP=true");
#else
    setenv("SPARTAN_MENU_CONFIRM_SWAP","true",1);
#endif
    assert(system_param(1000,&enter_btn)==0 && enter_btn==0); /* Truthy 'true' wins (Circle) */

#ifdef _WIN32
    _putenv("SPARTAN_MENU_CONFIRM_SWAP=");
    _putenv("SPARTAN_MENU_CONFIRM=");
#else
    unsetenv("SPARTAN_MENU_CONFIRM_SWAP");
    unsetenv("SPARTAN_MENU_CONFIRM");
#endif

    stub_menu_confirm_swap = 1;
    assert(system_param(1000,&enter_btn)==0 && enter_btn==0);
    stub_menu_confirm_swap = 0;
    assert(system_param(1000,&enter_btn)==0 && enter_btn==1);

    puts("services test: ok");
    return 0;
}
