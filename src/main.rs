#[repr(C,align(16))]
struct Heap {
    size_block : usize,
    block_flags : bool,
    next_block : *mut Heap,
}

const STDOUT_FILENO : i32 = 1;
const STDIN_FILENO : i32 = 0;
const STDERR_FILENO : i32 = -1;

static mut HEAD_BLOCK : *mut core::ffi::c_void = core::ptr::null_mut();
static mut TAIL_BLOCK : *mut core::ffi::c_void = core::ptr::null_mut();

static mut HEAD_HEAP : *mut Heap = core::ptr::null_mut();
static mut TAIL_HEAP : *mut Heap = core::ptr::null_mut();

#[unsafe(no_mangle)]
unsafe fn sys_brk(addr : *mut core::ffi::c_void) -> *mut core::ffi::c_void {
    unsafe {
        let mut retval : *mut core::ffi::c_void;
        core::arch::asm!(
           "syscall",
            in("rax") 12usize,
            in("rdi") addr,
            lateout("rax") retval
        );
        retval
    }
}

#[unsafe(no_mangle)]
unsafe fn sbrk(size : usize) -> *mut core::ffi::c_void {
    unsafe {
        let current_block : *mut core::ffi::c_void = sys_brk(core::ptr::null_mut());
        let expand_block : *mut core::ffi::c_void = (current_block as *mut u8).add(size) as *mut core::ffi::c_void;
        if sys_brk(expand_block).is_null() {
            return core::ptr::null_mut();
        }
        if HEAD_BLOCK.is_null() { HEAD_BLOCK = current_block }
        TAIL_BLOCK = expand_block;
        current_block
    }
}

#[unsafe(no_mangle)]
unsafe fn search_block_free(size : usize) -> *mut Heap {
    unsafe {
        let mut current_block : *mut Heap = HEAD_HEAP;
        while !current_block.is_null() {
            if (*current_block).block_flags && (*current_block).size_block >= size {
                return current_block;
            }
            current_block = (*current_block).next_block;
        }
        core::ptr::null_mut()
    }
}

#[unsafe(no_mangle)]
unsafe fn allocated(size : usize) -> *mut core::ffi::c_void {
    unsafe {
        let new_block : *mut Heap = search_block_free(size);
        if !new_block.is_null() {
            (*new_block).block_flags = false;
            return (new_block as *mut u8).add(core::mem::size_of::<Heap>()) as *mut core::ffi::c_void;
        }

        let new_mem : *mut core::ffi::c_void = sbrk(size + core::mem::size_of::<Heap>());
        if new_mem.is_null() {
            return core::ptr::null_mut();
        }
        let block : *mut Heap = new_mem as *mut Heap;
        
        (*block).block_flags = false;
        (*block).size_block = size;
        (*block).next_block = core::ptr::null_mut();

        if HEAD_HEAP.is_null() {
            HEAD_HEAP = block;
            TAIL_HEAP = block;
        }
        else {
            (*TAIL_HEAP).next_block = block;
            TAIL_HEAP = block;
        }
        (block as *mut u8).add(core::mem::size_of::<Heap>()) as *mut core::ffi::c_void
    }
}

#[unsafe(no_mangle)]
unsafe fn free(addr : *mut core::ffi::c_void) {
    unsafe {
        if addr.is_null() {
            return;
        }

        let block : *mut Heap = (addr as *mut u8).sub(core::mem::size_of::<Heap>()) as *mut Heap;
        (*block).block_flags = true;
    }
}

#[unsafe(no_mangle)]
unsafe fn write(fd : i32,s : &'static str) -> usize {
    unsafe {
        let mut retval : usize;
        core::arch::asm!(
           "syscall",
           in("rax") 1usize,
           in("rdi") fd,
           in("rsi") s.as_ptr(),
           in("rdx") s.len(),
           lateout("rax") retval
        );
        retval
    }
}

#[repr(usize)]
enum Signal {
    SaRestorer = 0x10000000 | 0x040000000,
    SIGINT =  2,
    SIGSEGV = 11,
}

#[repr(C,align(16))]
struct Sigaction {
    sa_handler : fn(i32) -> i32,
    sa_flags : usize,
    sa_restorer : unsafe fn()
}

#[unsafe(no_mangle)]
unsafe fn restorer_private() {
    unsafe {
        core::arch::asm!(
            "syscall",
            in("rax") 15usize,
            in("rdi") 0,
        );
    }
}

impl Sigaction {
    #[unsafe(no_mangle)]
    fn new(handler : fn(i32) -> i32,flags : Signal) -> Sigaction {
        Sigaction {
            sa_handler : handler,
            sa_flags : flags as usize,
            sa_restorer : restorer_private,
        }
    }
    fn as_mut_ptr(&mut self) -> *mut Sigaction {
        self as *mut Sigaction
    }
    fn build(&mut self,signal : Signal) -> Result<i32,i32> {
        unsafe {
            let mut retval : i32;
            core::arch::asm!(
                "syscall",
                in("rax") 13usize,
                in("rdi") signal as usize,
                in("rsi") self.as_mut_ptr(),
                in("rdx") 0,
                in("r10") core::mem::size_of::<core::ffi::c_long>(),
                lateout("rax") retval,
            );
            if retval < 0 { return Err(-1);}
            Ok(retval)
        }
    }
}

#[unsafe(no_mangle)]
fn handler(_signal : i32) -> i32 {
    println!("Handler recieve");
    panic!("panic handler");
}

fn main() {
    unsafe {
        let _sigac = Sigaction::new(handler,Signal::SaRestorer).build(Signal::SIGINT).unwrap();
        let mut addr = allocated(1024);
        free(addr);
        let mut addr2 = allocated(1024);
        write(STDOUT_FILENO,"Hello world");
        free(addr);
    }
}
