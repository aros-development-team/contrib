/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The C side of the aros-compat crate: what has to be done with the AROS C
    library's own primitives or with exec and dos directly.
*/
#include <exec/types.h>
#include <exec/tasks.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <dos/var.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include <errno.h>
#include <string.h>
#include <unistd.h>

/* posixc.library: the DOS file handle behind a descriptor. */
extern int __get_default_file(int file_descriptor, long *file_handle);

/* The program's own process, recorded before any thread exists: threads are
   not shell processes, and the command path is the shell's. */
static struct Process *main_process;

static void __attribute__((constructor)) aros_compat_init(void)
{
    main_process = (struct Process *)FindTask(NULL);
}

static BOOL is_file(CONST_STRPTR path)
{
    BOOL found = FALSE;
    BPTR lock = Lock(path, SHARED_LOCK);

    if (lock)
    {
        struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);

        if (fib)
        {
            found = Examine(lock, fib) && fib->fib_DirEntryType < 0;
            FreeDosObject(DOS_FIB, fib);
        }
        UnLock(lock);
    }
    return found;
}

/*
    Finds the program `name` the way the shell does: a name with a volume or
    a directory is taken as it is, anything else is looked for in the current
    directory, in the directories of the shell's command path and in C:.
    Writes the path to `buf`; returns 0, or -1 when there is no such file.
*/
int aros_compat_find_program(const char *name, char *buf, long size)
{
    struct CommandLineInterface *cli = NULL;

    if (size <= 0 || strlen(name) >= (size_t)size)
        return -1;

    if (strchr(name, ':') || strchr(name, '/'))
    {
        strcpy(buf, name);
        return is_file((CONST_STRPTR)buf) ? 0 : -1;
    }

    strcpy(buf, name);
    if (is_file((CONST_STRPTR)buf))
        return 0;

    if (main_process && main_process->pr_Task.tc_Node.ln_Type == NT_PROCESS)
        cli = BADDR(main_process->pr_CLI);

    if (cli)
    {
        /* A BPTR list of { next, lock } pairs. */
        BPTR *dir;

        for (dir = BADDR(cli->cli_CommandDir); dir; dir = BADDR(dir[0]))
        {
            if (NameFromLock(dir[1], (STRPTR)buf, size)
                && AddPart((STRPTR)buf, (CONST_STRPTR)name, size)
                && is_file((CONST_STRPTR)buf))
                return 0;
        }
    }

    if (strlen(name) + 3 <= (size_t)size)
    {
        strcpy(buf, "C:");
        strcat(buf, name);
        if (is_file((CONST_STRPTR)buf))
            return 0;
    }

    return -1;
}

/*
    A child process, shared with process.rs (`struct Control` there has the
    same layout). The creator fills in the first part; the child reports in
    the second.
*/
struct aros_child
{
    const char *file;           /* the program, a path */
    const char *args;           /* its argument line, ending in a newline */
    LONG arglen;
    ULONG stack;                /* for the program, in bytes */

    struct Task *waiter;        /* the task in aros_compat_start/_wait */
    ULONG sigmask;

    struct Task *task;          /* the child, while the program runs */
    LONG rc;                    /* the program's return code */
    LONG error;                 /* errno value when it could not be loaded */
    volatile LONG started;      /* the program was loaded, or error is set */
    volatile LONG done;         /* the child is finished with this structure */
};

/*
    A copy of this program's shell command path for a child: the tasks that
    start children are threads, which have none to inherit. The list is laid
    out as dos.library and C:Path do it (a { next, lock } pair of BPTRs
    from AllocVec() per directory) and belongs to the new process once that
    exists.
*/
static BPTR copy_path(void)
{
    struct CommandLineInterface *cli = NULL;
    BPTR path = BNULL, *link = &path, *dir;

    if (main_process && main_process->pr_Task.tc_Node.ln_Type == NT_PROCESS)
        cli = BADDR(main_process->pr_CLI);
    if (!cli)
        return BNULL;

    for (dir = BADDR(cli->cli_CommandDir); dir; dir = BADDR(dir[0]))
    {
        BPTR *node = AllocVec(2 * sizeof(BPTR), MEMF_CLEAR);

        if (!node)
            break;
        if (!(node[1] = DupLock(dir[1])))
        {
            FreeVec(node);
            break;
        }
        *link = MKBADDR(node);
        link = &node[0];
    }

    return path;
}

static void free_path(BPTR path)
{
    BPTR *node = BADDR(path), *next;

    for (; node; node = next)
    {
        next = BADDR(node[0]);
        UnLock(node[1]);
        FreeVec(node);
    }
}

/* The size of the stack a program gets: the one this program was given. */
static ULONG program_stack(void)
{
    ULONG size = 0;

    if (main_process)
        size = (IPTR)main_process->pr_Task.tc_SPUpper - (IPTR)main_process->pr_Task.tc_SPLower;

    return size > 1024 * 1024 ? size : 1024 * 1024;
}

/*
    The entry of a child process: loads the program and runs it with the
    standard streams, the current directory and the local variables the
    process was created with. It has a shell environment of its own, so the
    program starts like one run from a shell, with nothing shared with the
    C library state of this program.
*/
static LONG child_entry(void)
{
    struct Task *me = FindTask(NULL);
    struct aros_child *child = me->tc_UserData;
    BPTR seg = LoadSeg((CONST_STRPTR)child->file);

    if (!seg)
    {
        child->error = ENOEXEC;
    }
    else
    {
        SetProgramName((CONST_STRPTR)child->file);
        child->task = me;
    }
    child->started = 1;
    Signal(child->waiter, child->sigmask);

    if (seg)
    {
        child->rc = RunCommand(seg, child->stack, (STRPTR)child->args, child->arglen);

        Flush(Output());
        if (((struct Process *)me)->pr_CES)
            Flush(((struct Process *)me)->pr_CES);
        UnLoadSeg(seg);
    }

    /* Until this task is gone: the waiter may free the structure and end
       the program whose code this is. */
    Forbid();
    child->task = NULL;
    child->done = 1;
    Signal(child->waiter, child->sigmask);

    return 0;
}

/* Makes `envp` ("NAME=value" strings) the local variables of this process. */
static void set_environment(char *const envp[])
{
    struct Process *me = (struct Process *)FindTask(NULL);
    struct LocalVar *var, *next;
    char name[256];
    int i;

    ForeachNodeSafe(&me->pr_LocalVars, var, next)
    {
        if (var->lv_Node.ln_Type == LV_VAR && var->lv_Node.ln_Name)
        {
            strncpy(name, var->lv_Node.ln_Name, sizeof(name) - 1);
            name[sizeof(name) - 1] = '\0';
            DeleteVar((CONST_STRPTR)name, GVF_LOCAL_ONLY | LV_VAR);
        }
    }

    for (i = 0; envp[i]; i++)
    {
        const char *eq = strchr(envp[i], '=');
        size_t len = eq ? (size_t)(eq - envp[i]) : 0;

        if (len > 0 && len < sizeof(name))
        {
            memcpy(name, envp[i], len);
            name[len] = '\0';
            SetVar((CONST_STRPTR)name, (CONST_STRPTR)(eq + 1), -1, GVF_LOCAL_ONLY | LV_VAR);
        }
    }
}

/* The DOS file handle of descriptor `fd`. */
static BPTR handle_of(int fd)
{
    long handle = 0;

    if (fd < 0 || __get_default_file(fd, &handle) != 0)
        return BNULL;

    return (BPTR)handle;
}

/*
    Starts the program `child->file` as a process of its own, with the
    environment `envp` ("NAME=value" strings), the current directory `cwd`
    and the descriptors fds[0..2] as its standard input, output and error.
    The descriptors stay this program's: they have to remain open until
    aros_compat_wait() returns.

    Returns 0 once the program is loaded and running, or an errno value. To
    be called from a task made for this child alone: the task's local
    variables are replaced, and the same task has to call aros_compat_wait().
*/
int aros_compat_start(struct aros_child *child, char *const envp[],
                      const char *cwd, const int fds[3])
{
    BPTR in = handle_of(fds[0]), out = handle_of(fds[1]), err = handle_of(fds[2]);
    BPTR dir, path;
    BYTE sig;
    struct Process *proc;

    if (!in || !out || !err)
        return EBADF;

    if ((sig = AllocSignal(-1)) < 0)
        return EAGAIN;

    if (!(dir = Lock((CONST_STRPTR)cwd, SHARED_LOCK)))
    {
        FreeSignal(sig);
        return ENOENT;
    }

    set_environment(envp);

    child->stack = program_stack();
    child->waiter = FindTask(NULL);
    child->sigmask = 1UL << sig;
    child->task = NULL;
    child->rc = 0;
    child->error = 0;
    child->started = 0;
    child->done = 0;
    SetSignal(0, child->sigmask);

    path = copy_path();
    proc = CreateNewProcTags(
        NP_Entry,       (IPTR)child_entry,
        NP_UserData,    (IPTR)child,
        NP_Name,        (IPTR)child->file,
        NP_StackSize,   262144,
        NP_Input,       (IPTR)in,
        NP_Output,      (IPTR)out,
        NP_Error,       (IPTR)err,
        NP_CloseInput,  FALSE,
        NP_CloseOutput, FALSE,
        NP_CloseError,  FALSE,
        NP_CurrentDir,  (IPTR)dir,
        NP_Cli,         TRUE,
        NP_Path,        (IPTR)path,
        NP_CopyVars,    TRUE,
        TAG_DONE);

    if (!proc)
    {
        free_path(path);
        UnLock(dir);
        FreeSignal(sig);
        child->sigmask = 0;
        child->done = 1;
        return EAGAIN;
    }

    while (!child->started)
        Wait(child->sigmask);

    return child->error;
}

/*
    Waits for the child started with aros_compat_start() to end and returns
    the return code of its program. By the task that started it, once.
*/
long aros_compat_wait(struct aros_child *child)
{
    BYTE sig = -1;
    ULONG mask = child->sigmask;

    while (!child->done)
        Wait(mask);

    while (mask >>= 1)
        sig++;
    FreeSignal(sig + 1);
    child->sigmask = 0;

    return child->rc;
}

/*
    Sends the child the break signal a Ctrl-C in its shell would, if its
    program is still running.
*/
void aros_compat_break(struct aros_child *child)
{
    Forbid();
    if (!child->done && child->task)
        Signal(child->task, SIGBREAKF_CTRL_C);
    Permit();
}

/* A file handle of its own on the file behind descriptor `fd`, positioned
   at the end, or one on NIL: when there is none to be had. */
static BPTR own_handle(int fd)
{
    BPTR handle = handle_of(fd), lock, own = BNULL;

    if (handle && !IsInteractive(handle) && (lock = DupLockFromFH(handle)))
    {
        if ((own = OpenFromLock(lock)))
            Seek(own, 0, OFFSET_END);
        else
            UnLock(lock);
    }

    return own ? own : Open((CONST_STRPTR)"NIL:", MODE_OLDFILE);
}

/*
    Starts the shell command line `command` as a process that outlives this
    program, with the environment `envp` and the current directory `cwd`.
    Its standard input is NIL:; its output and error go to the files behind
    fd_out and fd_err, or to NIL: (-1, or not a file). Nothing is known of
    the process afterwards. Returns 0 or an errno value. To be called from a
    task made for it: the task's local variables are replaced.
*/
int aros_compat_start_detached(const char *command, char *const envp[],
                               const char *cwd, int fd_out, int fd_err)
{
    BPTR in, out, err, dir, old, path;
    LONG result;

    if (!(dir = Lock((CONST_STRPTR)cwd, SHARED_LOCK)))
        return ENOENT;

    in = Open((CONST_STRPTR)"NIL:", MODE_OLDFILE);
    out = own_handle(fd_out);
    err = own_handle(fd_err);
    if (!in || !out || !err)
    {
        if (in) Close(in);
        if (out) Close(out);
        if (err) Close(err);
        UnLock(dir);
        return EIO;
    }

    set_environment(envp);

    /* The command inherits the current directory of its starter. The
       handles are the command's from here on, whatever the result. */
    path = copy_path();
    old = CurrentDir(dir);
    result = SystemTags((CONST_STRPTR)command,
        SYS_Asynch,     TRUE,
        SYS_Input,      (IPTR)in,
        SYS_Output,     (IPTR)out,
        SYS_Error,      (IPTR)err,
        NP_StackSize,   program_stack(),
        NP_Path,        (IPTR)path,
        TAG_DONE);
    CurrentDir(old);
    UnLock(dir);
    if (result == -1)
        free_path(path);

    return result == -1 ? EAGAIN : 0;
}

/*
    Waits up to `micros` microseconds for input on descriptor `fd`, which has
    to be an interactive stream (a console). Returns 1 when a read would not
    block, 0 on a timeout, -1 when the descriptor has no file handle.
*/
int aros_compat_wait_char(int fd, long micros)
{
    long handle = 0;

    if (__get_default_file(fd, &handle) != 0 || !handle)
        return -1;

    return WaitForChar((BPTR)handle, micros) ? 1 : 0;
}
