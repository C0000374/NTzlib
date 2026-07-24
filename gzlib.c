/* gzlib.c -- zlib functions common to reading and writing gzip files
 * Copyright (C) 2004-2026 Mark Adler
 * For conditions of distribution and use, see copyright notice in zlib.h
 */

#define _NO_CRT_STDIO_INLINE
#include <NTEXP.h>
#include "gzguts.h"

extern PVOID HeapHandle;

#if defined(__DJGPP__)
#  define LSEEK llseek
#elif defined(_WIN32) && !defined(__BORLANDC__) && !defined(UNDER_CE)
#  define LSEEK _lseeki64
#elif defined(_LARGEFILE64_SOURCE) && _LFS64_LARGEFILE-0
#  define LSEEK lseek64
#else
#  define LSEEK lseek
#endif

/* Reset gzip file state */
local void gz_reset(gz_statep state) {
    state->x.have = 0;              /* no output data available */
    if (state->mode == GZ_READ) {   /* for reading ... */
        state->eof = 0;             /* not at end of file */
        state->past = 0;            /* have not read past end yet */
        state->how = LOOK;          /* look for gzip header */
        state->junk = -1;           /* mark first member */
    }
    else                            /* for writing ... */
        state->reset = 0;           /* no deflateReset pending */
    state->again = 0;               /* no stalled i/o yet */
    state->skip = 0;                /* no seek request pending */
    gz_error(state, Z_OK, NULL);    /* clear error */
    state->x.pos = 0;               /* no uncompressed data yet */
    state->strm.avail_in = 0;       /* no input data yet */
}

/* Open a gzip file either by name or file descriptor. */
local gzFile gz_open(PCWSTR path, HANDLE fd, const char* mode) {
    gz_statep state;
    int exclusive = 0;
    BOOLEAN bStatus;
    NTSTATUS Status;
    UINT32 DesiredAccess;
    UINT32 CreateDisposition;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    FILE_STANDARD_INFORMATION FileStdInfo;
    FILE_POSITION_INFORMATION FilePosInfo;
    WCHAR Buffer[MAX_PATH];

    /* check input */
    if (path == NULL || mode == NULL)
        return NULL;

    /* allocate gzFile structure to return */
    state = RtlAllocateHeap(HeapHandle, 0, sizeof(gz_state));
    if (state == NULL)
        return NULL;
    state->size = 0;            /* no buffers allocated yet */
    state->want = GZBUFSIZE;    /* requested buffer size */
    state->err = Z_OK;          /* no error yet */
    state->msg = NULL;          /* no error message yet */

    /* interpret mode */
    state->mode = GZ_NONE;
    state->level = Z_DEFAULT_COMPRESSION;
    state->strategy = Z_DEFAULT_STRATEGY;
    state->direct = 0;
    while (*mode) {
        if (*mode >= '0' && *mode <= '9')
            state->level = *mode - '0';
        else
            switch (*mode) {
            case 'r':
                state->mode = GZ_READ;
                break;
#ifndef NO_GZCOMPRESS
            case 'w':
                state->mode = GZ_WRITE;
                break;
            case 'a':
                state->mode = GZ_APPEND;
                break;
#endif
            case '+':       /* can't read and write at the same time */
                RtlFreeHeap(HeapHandle, 0, state);
                return NULL;
            case 'b':       /* ignore -- will request binary anyway */
                break;
            case 'x':
                exclusive = 1;
                break;
            case 'f':
                state->strategy = Z_FILTERED;
                break;
            case 'h':
                state->strategy = Z_HUFFMAN_ONLY;
                break;
            case 'R':
                state->strategy = Z_RLE;
                break;
            case 'F':
                state->strategy = Z_FIXED;
                break;
            case 'G':
                state->direct = -1;
                break;
            case 'T':
                state->direct = 1;
                break;
            default:        /* could consider as an error, but just ignore */
                ;
            }
        mode++;
    }

    /* must provide an "r", "w", or "a" */
    if (state->mode == GZ_NONE) {
        RtlFreeHeap(HeapHandle, 0, state);
        return NULL;
    }

    /* direct is 0, 1 if "T", or -1 if "G" (last "G" or "T" wins) */
    if (state->mode == GZ_READ) {
        if (state->direct == 1) {
            /* can't force a transparent read */
            RtlFreeHeap(HeapHandle, 0, state);
            return NULL;
        }
        if (state->direct == 0)
            /* default when reading is auto-detect of gzip vs. transparent --
               start with a transparent assumption in case of an empty file */
            state->direct = 1;
    }
    else if (state->direct == -1) {
        /* "G" has no meaning when writing -- disallow it */
        RtlFreeHeap(HeapHandle, 0, state);
        return NULL;
    }
    /* if reading, direct == 1 for auto-detect, -1 for gzip only; if writing or
       appending, direct == 0 for gzip, 1 for transparent (copy in to out) */

       /* save the path name for error messages */

    if (fd == INVALID_HANDLE_VALUE) {

        if (RtlGetFullPathName_U(path, MAX_PATH, Buffer, NULL) == 0) {
            RtlFreeHeap(HeapHandle, 0, state);
            return NULL;
        }

        if (!RtlDosPathNameToNtPathName_U(Buffer, &state->path, NULL, NULL)) {
            RtlFreeHeap(HeapHandle, 0, state);
            return NULL;
        }
    }
    else {
        bStatus = RtlCreateUnicodeString(&state->path, path);
        if (!bStatus) {
            RtlFreeHeap(HeapHandle, 0, state);
            return NULL;
        }
    }

    /* compute the flags for open() */

    if (state->mode == GZ_READ) {

        DesiredAccess = FILE_GENERIC_READ;
        CreateDisposition = FILE_OPEN;
    }
    else {
        DesiredAccess = FILE_GENERIC_WRITE;
        if (exclusive) CreateDisposition = FILE_CREATE;
        else CreateDisposition = FILE_SUPERSEDE;
    }

    /* open the file with the appropriate flags (or just use fd) */

    if (fd == INVALID_HANDLE_VALUE) {

        InitializeObjectAttributes(
            &ObjectAttributes,
            &state->path,
            OBJ_CASE_INSENSITIVE,
            NULL,
            NULL
        );

        Status = NtCreateFile(
            &state->fd,
            DesiredAccess,
            &ObjectAttributes,
            &IoStatusBlock,
            NULL,
            FILE_ATTRIBUTE_NORMAL,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            CreateDisposition,
            FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT,
            NULL,
            0
        );
        if (!NT_SUCCESS(Status)) {
            RtlFreeUnicodeString(&state->path);
            RtlFreeHeap(HeapHandle, 0, state);
            return NULL;
        }
    }
    else state->fd = fd;

    if (state->mode == GZ_APPEND) {

        Status = NtQueryInformationFile(
            state->fd,
            &IoStatusBlock,
            &FileStdInfo,
            sizeof(FILE_STANDARD_INFORMATION),
            FileStandardInformation
        );
        if (!NT_SUCCESS(Status)) {

            if (fd == INVALID_HANDLE_VALUE) NtClose(state->fd);
            RtlFreeUnicodeString(&state->path);
            RtlFreeHeap(HeapHandle, 0, state);
            return NULL;
        }

        FilePosInfo.CurrentByteOffset.QuadPart = FileStdInfo.EndOfFile.QuadPart;

        Status = NtSetInformationFile(
            state->fd,
            &IoStatusBlock,
            &FilePosInfo,
            sizeof(FILE_POSITION_INFORMATION),
            FilePositionInformation
        );
        if (!NT_SUCCESS(Status)) {

            if (fd == INVALID_HANDLE_VALUE) NtClose(state->fd);
            RtlFreeUnicodeString(&state->path);
            RtlFreeHeap(HeapHandle, 0, state);
            return NULL;
        }

        state->mode = GZ_WRITE;
    }

    /* save the current position for rewinding (only if reading) */
    if (state->mode == GZ_READ) {

        Status = NtQueryInformationFile(
            state->fd,
            &IoStatusBlock,
            &FilePosInfo,
            sizeof(FILE_POSITION_INFORMATION),
            FilePositionInformation
        );
        if (!NT_SUCCESS(Status)) state->start = 0;
        else state->start = FilePosInfo.CurrentByteOffset.QuadPart;
    }

    /* initialize stream */
    gz_reset(state);

    /* return stream */
    return (gzFile)state;
}

/* -- see zlib.h -- */
gzFile ZEXPORT gzopen(const char* path, const char* mode) {

    PWSTR Buffer;
    gzFile Result;

    Buffer = RtlAllocateHeap(HeapHandle, 0, (strlen(path) + 1) * sizeof(WCHAR));
    mbstowcs(Buffer, path, strlen(path) + 1);

    Result = gzopen_w(Buffer, mode);

    RtlFreeHeap(HeapHandle, 0, Buffer);
    return Result;
}

/* -- see zlib.h -- */
gzFile ZEXPORT gzopen64(const char* path, const char* mode) {
    return gzopen(path, mode);
}

/* -- see zlib.h -- */
gzFile ZEXPORT gzdopen(HANDLE fd, const char* mode) {
    PWSTR path;         /* identifier for error messages */
    gzFile gz;

    if (fd == INVALID_HANDLE_VALUE || (path = RtlAllocateHeap(HeapHandle, 0, (9 + 3 * sizeof(HANDLE)) * sizeof(WCHAR))) == NULL)
        return NULL;

    _snwprintf(path, 9 + 3 * sizeof(HANDLE), L"<fd:0x%08X>", (UINT32)fd);

    gz = gz_open(path, fd, mode);
    RtlFreeHeap(HeapHandle, 0, path);
    return gz;
}

/* -- see zlib.h -- */
#ifdef WIDECHAR
gzFile ZEXPORT gzopen_w(const wchar_t* path, const char* mode) {
    return gz_open(path, INVALID_HANDLE_VALUE, mode);
}
#endif

/* -- see zlib.h -- */
int ZEXPORT gzbuffer(gzFile file, unsigned size) {
    gz_statep state;

    /* get internal structure and check integrity */
    if (file == NULL)
        return -1;
    state = (gz_statep)file;
    if (state->mode != GZ_READ && state->mode != GZ_WRITE)
        return -1;

    /* make sure we haven't already allocated memory */
    if (state->size != 0)
        return -1;

    /* check and set requested size */
    if ((size << 1) < size)
        return -1;              /* need to be able to double it */
    if (size < 8)
        size = 8;               /* needed to behave well with flushing */
    state->want = size;
    return 0;
}

/* -- see zlib.h -- */
int ZEXPORT gzrewind(gzFile file) {
    gz_statep state;
    NTSTATUS Status;
    IO_STATUS_BLOCK IoStatusBlock;
    FILE_POSITION_INFORMATION FilePosInfo;

    /* get internal structure */
    if (file == NULL)
        return -1;
    state = (gz_statep)file;

    /* check that we're reading and that there's no error */
    if (state->mode != GZ_READ ||
        (state->err != Z_OK && state->err != Z_BUF_ERROR))
        return -1;

    /* back up and start over */

    FilePosInfo.CurrentByteOffset.QuadPart = state->start;

    Status = NtSetInformationFile(
        state->fd,
        &IoStatusBlock,
        &FilePosInfo,
        sizeof(FILE_POSITION_INFORMATION),
        FilePositionInformation
    );
    if (!NT_SUCCESS(Status)) return -1;

    gz_reset(state);
    return 0;
}

/* -- see zlib.h -- */
z_off64_t ZEXPORT gzseek64(gzFile file, z_off64_t offset, int whence) {
    unsigned n;
    gz_statep state;
    NTSTATUS Status;
    IO_STATUS_BLOCK IoStatusBlock;
    FILE_POSITION_INFORMATION FilePosInfo;

    /* get internal structure and check integrity */
    if (file == NULL)
        return -1;
    state = (gz_statep)file;
    if (state->mode != GZ_READ && state->mode != GZ_WRITE)
        return -1;

    /* check that there's no error */
    if (state->err != Z_OK && state->err != Z_BUF_ERROR)
        return -1;

    /* can only seek from start or relative to current position */
    if (whence != SEEK_SET && whence != SEEK_CUR)
        return -1;

    /* normalize offset to a SEEK_CUR specification */
    if (whence == SEEK_SET)
        offset -= state->x.pos;
    else {
        offset += state->past ? 0 : state->skip;
        state->skip = 0;
    }

    /* if within raw area while reading, just go there */
    if (state->mode == GZ_READ && state->how == COPY &&
        state->x.pos + offset >= 0) {

        Status = NtQueryInformationFile(
            state->fd,
            &IoStatusBlock,
            &FilePosInfo,
            sizeof(FILE_POSITION_INFORMATION),
            FilePositionInformation
        );
        if (!NT_SUCCESS(Status)) return -1;

        FilePosInfo.CurrentByteOffset.QuadPart += offset - (z_off64_t)state->x.have;

        Status = NtSetInformationFile(
            state->fd,
            &IoStatusBlock,
            &FilePosInfo,
            sizeof(FILE_POSITION_INFORMATION),
            FilePositionInformation
        );
        if (!NT_SUCCESS(Status)) return -1;

        state->x.have = 0;
        state->eof = 0;
        state->past = 0;
        state->skip = 0;
        gz_error(state, Z_OK, NULL);
        state->strm.avail_in = 0;
        state->x.pos += offset;
        return state->x.pos;
    }

    /* calculate skip amount, rewinding if needed for back seek when reading */
    if (offset < 0) {
        if (state->mode != GZ_READ)         /* writing -- can't go backwards */
            return -1;
        offset += state->x.pos;
        if (offset < 0)                     /* before start of file! */
            return -1;
        if (gzrewind(file) == -1)           /* rewind, then skip to offset */
            return -1;
    }

    /* if reading, skip what's in output buffer (one less gzgetc() check) */
    if (state->mode == GZ_READ) {
        n = GT_OFF(state->x.have) || (z_off64_t)state->x.have > offset ?
            (unsigned)offset : state->x.have;
        state->x.have -= n;
        state->x.next += n;
        state->x.pos += n;
        offset -= n;
    }

    /* request skip (if not zero) */
    state->skip = offset;
    return state->x.pos + offset;
}

/* -- see zlib.h -- */
z_off_t ZEXPORT gzseek(gzFile file, z_off_t offset, int whence) {
    z_off64_t ret;

    ret = gzseek64(file, (z_off64_t)offset, whence);
    return ret == (z_off_t)ret ? (z_off_t)ret : -1;
}

/* -- see zlib.h -- */
z_off64_t ZEXPORT gztell64(gzFile file) {
    gz_statep state;

    /* get internal structure and check integrity */
    if (file == NULL)
        return -1;
    state = (gz_statep)file;
    if (state->mode != GZ_READ && state->mode != GZ_WRITE)
        return -1;

    /* return position */
    return state->x.pos + (state->past ? 0 : state->skip);
}

/* -- see zlib.h -- */
z_off_t ZEXPORT gztell(gzFile file) {
    z_off64_t ret;

    ret = gztell64(file);
    return ret == (z_off_t)ret ? (z_off_t)ret : -1;
}

/* -- see zlib.h -- */
z_off64_t ZEXPORT gzoffset64(gzFile file) {

    gz_statep state;
    NTSTATUS Status;
    IO_STATUS_BLOCK IoStatusBlock;
    FILE_POSITION_INFORMATION FilePosInfo;

    /* get internal structure and check integrity */
    if (file == NULL)
        return -1;
    state = (gz_statep)file;
    if (state->mode != GZ_READ && state->mode != GZ_WRITE)
        return -1;

    /* compute and return effective offset in file */

    Status = NtQueryInformationFile(
        state->fd,
        &IoStatusBlock,
        &FilePosInfo,
        sizeof(FILE_POSITION_INFORMATION),
        FilePositionInformation
    );
    if (!NT_SUCCESS(Status)) return -1;

    if (state->mode == GZ_READ)             /* reading */
        FilePosInfo.CurrentByteOffset.QuadPart -= state->strm.avail_in;     /* don't count buffered input */
    return FilePosInfo.CurrentByteOffset.QuadPart;
}

/* -- see zlib.h -- */
z_off_t ZEXPORT gzoffset(gzFile file) {
    z_off64_t ret;

    ret = gzoffset64(file);
    return ret == (z_off_t)ret ? (z_off_t)ret : -1;
}

/* -- see zlib.h -- */
int ZEXPORT gzeof(gzFile file) {
    gz_statep state;

    /* get internal structure and check integrity */
    if (file == NULL)
        return 0;
    state = (gz_statep)file;
    if (state->mode != GZ_READ && state->mode != GZ_WRITE)
        return 0;

    /* return end-of-file state */
    return state->mode == GZ_READ ? state->past : 0;
}

/* -- see zlib.h -- */
PWSTR ZEXPORT gzerror(gzFile file, int* errnum) {
    gz_statep state;

    /* get internal structure and check integrity */
    if (file == NULL)
        return NULL;
    state = (gz_statep)file;
    if (state->mode != GZ_READ && state->mode != GZ_WRITE)
        return NULL;

    /* return error information */
    if (errnum != NULL)
        *errnum = state->err;
    return state->err == Z_MEM_ERROR ? L"out of memory" :
        (state->msg == NULL ? L"" : state->msg);
}

/* -- see zlib.h -- */
void ZEXPORT gzclearerr(gzFile file) {
    gz_statep state;

    /* get internal structure and check integrity */
    if (file == NULL)
        return;
    state = (gz_statep)file;
    if (state->mode != GZ_READ && state->mode != GZ_WRITE)
        return;

    /* clear error and end-of-file */
    if (state->mode == GZ_READ) {
        state->eof = 0;
        state->past = 0;
    }
    gz_error(state, Z_OK, NULL);
}

/* Create an error message in allocated memory and set state->err and
   state->msg accordingly.  Free any previous error message already there.  Do
   not try to free or allocate space if the error is Z_MEM_ERROR (out of
   memory).  Simply save the error message as a static string.  If there is an
   allocation failure constructing the error message, then convert the error to
   out of memory. */
void ZLIB_INTERNAL gz_error(gz_statep state, int err, const char* msg) {
    /* free previously allocated message and clear */
    if (state->msg != NULL) {
        if (state->err != Z_MEM_ERROR)
            RtlFreeHeap(HeapHandle, 0, state->msg);
        state->msg = NULL;
    }

    /* if fatal, set state->x.have to 0 so that the gzgetc() macro fails */
    if (err != Z_OK && err != Z_BUF_ERROR && !state->again)
        state->x.have = 0;

    /* set error code, and if no message, then done */
    state->err = err;
    if (msg == NULL)
        return;

    /* for an out of memory error, return literal string when requested */
    if (err == Z_MEM_ERROR)
        return;

    /* construct error message with path */
    if ((state->msg = RtlAllocateHeap(HeapHandle, 0, (state->path.Length / sizeof(WCHAR) + strlen(msg) + 3) * sizeof(WCHAR))) ==
        NULL) {
        state->err = Z_MEM_ERROR;
        return;
    }

    _snwprintf(
        state->msg, 
        state->path.Length / sizeof(WCHAR) + strlen(msg) + 3,
        L"%s: %S", 
        state->path.Buffer,
        msg
    );
}

/* portably return maximum value for an int (when limits.h presumed not
   available) -- we need to do this to cover cases where 2's complement not
   used, since C standard permits 1's complement and sign-bit representations,
   otherwise we could just use ((unsigned)-1) >> 1 */
unsigned ZLIB_INTERNAL gz_intmax(void) {
#ifdef INT_MAX
    return INT_MAX;
#else
    unsigned p = 1, q;

    do {
        q = p;
        p <<= 1;
        p++;
    } while (p > q);
    return q >> 1;
#endif
}
