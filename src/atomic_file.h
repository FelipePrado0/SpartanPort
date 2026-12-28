/* Replaces a player's file in one step, for the runtime (C) and the GPU library (C++): the text goes
 * to <path>.tmp, reaches the disk and is renamed over <path>, so a full disk or a crash leaves the
 * old file whole. A link is followed, as fopen does, and the file keeps its permissions. */
#ifndef SPARTAN_ATOMIC_FILE_H
#define SPARTAN_ATOMIC_FILE_H
#include <stdio.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

typedef struct { FILE *file; char path[4096], temp[4104]; } AtomicFile;

/* Opens out->file for the new content; -1 when it cannot be written (a read-only file included). */
static inline int atomic_file_open(AtomicFile *out,const char *path,const char *mode) {
    int length=snprintf(out->path,sizeof(out->path),"%s",path);
    if (length<0 || (size_t)length>=sizeof(out->path)) return -1;
#ifdef _WIN32
    DWORD attributes=GetFileAttributesA(path);
    if (attributes!=INVALID_FILE_ATTRIBUTES) {
        if (attributes&FILE_ATTRIBUTE_READONLY) return -1;
        if (attributes&FILE_ATTRIBUTE_REPARSE_POINT) {
            HANDLE target=CreateFileA(path,0,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,OPEN_EXISTING,0,NULL);
            if (target==INVALID_HANDLE_VALUE) return -1;
            DWORD size=GetFinalPathNameByHandleA(target,out->path,sizeof(out->path),0);
            CloseHandle(target);
            if (!size || size>=sizeof(out->path)) return -1;
        }
    }
#else
    char *target=realpath(path,NULL);
    if (target) {
        length=snprintf(out->path,sizeof(out->path),"%s",target);
        free(target);
        if (length<0 || (size_t)length>=sizeof(out->path)) return -1;
        if (access(out->path,W_OK)) return -1;
    }
#endif
    snprintf(out->temp,sizeof(out->temp),"%s.tmp",out->path);
    out->file=fopen(out->temp,mode);
    return out->file ? 0 : -1;
}

/* Closes out->file and puts it in place; -1 leaves the old file as it was and no temporary one. */
static inline int atomic_file_commit(AtomicFile *out) {
    int ok=!ferror(out->file) && !fflush(out->file);
#ifdef _WIN32
    ok=ok && !_commit(_fileno(out->file));
#else
    struct stat old;
    if (!stat(out->path,&old)) (void)!fchmod(fileno(out->file),old.st_mode&07777); /* FAT has no modes: not an error */
    ok=ok && !fsync(fileno(out->file));
#endif
    if (fclose(out->file)) ok=0;
    out->file=NULL;
#ifdef _WIN32
    /* Windows refuses while another program (an antivirus, a reader) has the old file open: a moment, usually. */
    for (int attempt=0;ok;++attempt) {
        if (MoveFileExA(out->temp,out->path,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return 0;
        DWORD error=GetLastError();
        if ((error!=ERROR_ACCESS_DENIED && error!=ERROR_SHARING_VIOLATION) || attempt==9) break;
        Sleep(10);
    }
#else
    if (ok && !rename(out->temp,out->path)) return 0;
#endif
    remove(out->temp);
    return -1;
}
#endif
