#include <linux/module.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/hrtimer.h>
#include <linux/ktime.h>
#include <linux/percpu.h>
#include <linux/smp.h>
#include <linux/sched.h>
#include <linux/smp.h>
#include <asm/irq_regs.h>
#include <asm/ptrace.h>
#include <linux/io.h>
#include <linux/debugfs.h>
#include <linux/uaccess.h>
#include <linux/irq_work.h>
#include <linux/workqueue.h>
#include <linux/reboot.h>
#include <linux/cpumask.h>

static struct dentry *fault_dir;
static struct work_struct soft_lockup_work;

/* 
 * DEFINE_PER_CPU eliminates cache-line bouncing. Each core reads/writes 
 * strictly to its own local cache line.
 */
DEFINE_PER_CPU(atomic64_t, cpu_heartbeat);
DEFINE_PER_CPU(struct task_struct *, heartbeat_thread);
/* Storage for the extracted state of a locked CPU */
DEFINE_PER_CPU(struct pt_regs, crash_regs);
DEFINE_PER_CPU(int, crash_state_valid);
DEFINE_PER_CPU(struct task_struct *, crash_task);
/*storage for the lockless asynchronous IPI */
DEFINE_PER_CPU(call_single_data_t, crash_csd);
/*per cpu timer to monitor the next cpu */
DEFINE_PER_CPU(struct hrtimer, supervisor_timer);

/*
 * SOFT LOCKUP: The CPU spins endlessly, starving the heartbeat thread.
 * However, hardware interrupts (IRQs) remain enabled.
 * EXPECTED WATCHDOG BEHAVIOR: Phase 2 IPI succeeds, registers are dumped.
 */
static void execute_soft_lockup(struct work_struct *work)
{
    pr_emerg("FAULT INJECTION: Soft lockup triggered on CPU %d\n", smp_processor_id());
    while (1) {
        cpu_relax(); /* Keeps the pipeline happy, but never yields to scheduler */
    }
}

/*
 * HARD LOCKUP: The CPU disables interrupts and spins endlessly.
 * EXPECTED WATCHDOG BEHAVIOR: Phase 2 IPI is ignored. Watchdog correctly
 * identifies a hard lockup state and reports it.
 */
static void execute_hard_lockup(void *info)
{
    pr_emerg("FAULT INJECTION: Hard lockup triggered on CPU %d\n", smp_processor_id());
    local_irq_disable(); /* Mask IRQs at the ARM CPSR level */
    while (1) {
        cpu_relax();
    }
}

/*
 * Userspace interface. Expects format: "<Type> <CPU>"
 * Example: "S 1" (Soft lock CPU 1) or "H 2" (Hard lock CPU 2)
 */
static ssize_t fault_write(struct file *file, const char __user *user_buf,
                           size_t count, loff_t *ppos)
{
    char buf[16];
    int target_cpu;
    char lock_type;

    if (count >= sizeof(buf))
        return -EINVAL;
    if (copy_from_user(buf, user_buf, count))
        return -EFAULT;
    buf[count] = '\0';

    if (sscanf(buf, "%c %d", &lock_type, &target_cpu) != 2)
        return -EINVAL;

    if (!cpu_online(target_cpu))
        return -EINVAL;

    /* smp_call_function_single forces the target CPU to run our lockup function */
    if (lock_type == 'S' || lock_type == 's') {
    	INIT_WORK(&soft_lockup_work, execute_soft_lockup);
	/* schedule_work_on forces the work to execute in process context on target CPU */
        schedule_work_on(target_cpu, &soft_lockup_work);
    } else if (lock_type == 'H' || lock_type == 'h') {
        smp_call_function_single(target_cpu, execute_hard_lockup, NULL, 0);
    } else {
        return -EINVAL;
    }

    return count;
}

static const struct file_operations fault_fops = {
    .write = fault_write,
};

/*
 * Raspberry Pi 2 (BCM2836/BCM2837) Physical Peripheral Base is 0x3F000000.
 * The primary PL011 UART (UART0) is at offset 0x201000.
 */
#define BCM283X_PERIPH_BASE 0x3f000000
#define UART0_PHYS_BASE (BCM283X_PERIPH_BASE + 0X201000)

/*PL011 Rgesiter Offsets */
#define UART0_DR 0x00 // Data Register
#define UART0_FR 0x18 //Flag Register

/*  Flag Register bits*/
#define UART0_FR_TXFF (1<<5) /* Transmit FIFO Full bit */

static void __iomem *uart_base;

#define HEARTBEAT_INTERVAL_MS 100
#define TIMEOUT_THRESHOLD_NS (500ULL * 1000000ULL) //500ms threshold


/*
 * THE IPI HANDLER: Executed by the STUCK CPU.
 * When we shoot an IPI at the locked core, it drops into interrupt context.
 * The kernel automatically pushes the interrupted registers to the stack.
 */
static void capture_cpu_state_ipi(void *info){
	int cpu = smp_processor_id();
	/* get_irq_regs() retrieves the registers pushed onto the stack 
       exactly when this core was interrupted. */
	struct pt_regs *regs = get_irq_regs();
	
	/* 
     * Because this executes directly on the offending CPU, 'current' 
     * reliably points to the task that was just interrupted.
     */
	per_cpu(crash_task, cpu) = current;

	if(regs){
		memcpy(&per_cpu(crash_regs, cpu), regs, sizeof(struct pt_regs));
		per_cpu(crash_state_valid, cpu) = 1;

		/*
         * ARM architecture specific macros abstracts away 32-bit (armv7)
         * vs 64-bit (aarch64) register naming.
         */
        pr_emerg("CRASH CAPTURE CPU %d: PC=0x%lx, SP=0x%lx\n",
                 cpu, instruction_pointer(regs), user_stack_pointer(regs));
	}
}

/*
 * Polling UART transmit: NO LOCKS, NO SEMAPHORES, NO SLEEPING.
 */
static void emergency_uart_putc(char c){
	if(!uart_base) return;

	/* Poll the Flag Register until the Transmit FIFO is no longer full */
	while(readl(uart_base + UART0_FR) & UART0_FR_TXFF) cpu_relax();

	writel(c, uart_base + UART0_DR);
}

static void emergency_uart_puts(const char *str){
	while(*str){
		if(*str == '\n') emergency_uart_putc('\r');
		emergency_uart_putc(*str++);
	}
}

/* 
 * A lockless hex-to-string converter. 
 * Standard snprintf() relies on kernel libraries which might be paged out 
 * or corrupted during a system-wide crash.
 */
static void emergency_dump_hex(unsigned long val)
{
    char buf[17];
    int i, start_idx;
    
    buf[16] = '\0';
    for (i = 15; i >= 0; i--) {
        int nibble = val & 0xF;
        buf[i] = (nibble < 10) ? ('0' + nibble) : ('A' + (nibble - 10));
        val >>= 4;
    }
    
    /* Strip leading zeros for readability */
    for (start_idx = 0; start_idx < 15; start_idx++) {
        if (buf[start_idx] != '0') break;
    }
    
    emergency_uart_puts("0x");
    emergency_uart_puts(&buf[start_idx]);
}


/*
 * The per-CPU worker thread.
 * Pinned to a specific core, it periodically wakes up, updates the atomic
 * timestamp, and goes back to sleep.
 */

static int heartbeat_worker(void *data)
{
	int cpu = smp_processor_id();

	while(!kthread_should_stop()){
		atomic64_set(&per_cpu(cpu_heartbeat, cpu), ktime_get_mono_fast_ns());
		msleep(HEARTBEAT_INTERVAL_MS);
	}
	return 0;
}

static void introspect_locked_cpu(int cpu){
	pr_emerg("WATCHDOG: CPU %d is unresponsive! Sending IPI...\n", cpu);

    /* Reset state before firing */
	per_cpu(crash_state_valid, cpu) = 0;
	per_cpu(crash_task, cpu) = NULL;

	/*
	 * smp_call_function_single_async is lockless and safe for hardirq context,
 * and is fully exported for module use.
     */
	if(smp_call_function_single_async(cpu, &per_cpu(crash_csd, cpu))){
		pr_emerg("-> FAILED to send IPI to CPU %d (Hardware fault)\n", cpu);
		return;
	}
	/*
     * The IPI is asynchronous. We delay for a fraction of a millisecond
     * to give the stuck core time to receive the interrupt and write
     * its state to our per_cpu variables.
     */
	udelay(100);

	if(per_cpu(crash_state_valid, cpu)){
		struct task_struct *stuck_task = per_cpu(crash_task, cpu);
		if(stuck_task){
			pr_emerg("-> Offending Task: %s (PID: %d)\n", stuck_task->comm, stuck_task->pid);
		}
        emergency_uart_puts("\n\n*** KERNEL WATCHDOG TRIGGERED ***\n");
        emergency_uart_puts("HARDWARE DUMP FOR CPU: ");
        emergency_dump_hex(cpu);
        emergency_uart_puts("\n");
        
        emergency_uart_puts("PC: ");
        emergency_dump_hex(instruction_pointer(&per_cpu(crash_regs, cpu)));
        emergency_uart_puts("\nSP: ");
        emergency_dump_hex(user_stack_pointer(&per_cpu(crash_regs, cpu)));
        emergency_uart_puts("\n*********************************\n\n");
	/* NEW: Bring the system down immediately without syncing disks */
    	emergency_uart_puts("INITIATING EMERGENCY REBOOT...\n");
	emergency_restart();
	}
	else{
			/*
         * If crash_state_valid is still 0, the CPU ignored the IPI.
         * You have proven a Hard Lockup (IRQs disabled / spinlock deadlock).
         */
        pr_emerg("-> IPI ignored by CPU %d (Hard Lockup! IRQs are masked.)\n", cpu);
    }

}
/*
 * The Supervisor. Runs in HRTIMER_MODE_REL_HARD (Hardirq context).
 * Preempts currently running threads to verify heartbeats.
 */

static enum hrtimer_restart supervisor_callback(struct hrtimer *timer){

	int this_cpu = smp_processor_id();
	int target_cpu = (this_cpu + 1) % num_online_cpus();
	u64 current_time = ktime_get_mono_fast_ns();
	u64 last_beat = atomic64_read(&per_cpu(cpu_heartbeat, target_cpu));
	if(last_beat > 0 && (current_time - last_beat) > TIMEOUT_THRESHOLD_NS) {
		atomic64_set(&per_cpu(cpu_heartbeat, target_cpu), 0);
		pr_emerg("WATCHDOG: CPU %d detected CPU %d is unresponsive! Latency: %llu ns\n", this_cpu, target_cpu, current_time - last_beat);
		introspect_locked_cpu(target_cpu);
	}
	hrtimer_forward_now(timer, ms_to_ktime(HEARTBEAT_INTERVAL_MS * 2));
	return HRTIMER_RESTART;
}

/*
 * Helper to start timers on their respective cores via IPI.
 * hrtimer_start() executes locally, so we must invoke it from the target CPU.
 */

static void start_local_timer_ipi(void *info){
	int cpu = smp_processor_id();
	struct hrtimer *timer = &per_cpu(supervisor_timer, cpu);

	hrtimer_init(timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL_PINNED_HARD);
	timer->function = supervisor_callback;

	hrtimer_start(timer, ms_to_ktime(HEARTBEAT_INTERVAL_MS * 2), HRTIMER_MODE_REL_PINNED_HARD);

}

static int __init watchdog_init(void){
	
	int cpu;
	struct task_struct *tsk;
	
	fault_dir = debugfs_create_dir("watchdog_test", NULL);
    	debugfs_create_file("inject", 0200, fault_dir, NULL, &fault_fops);	
	
	uart_base = ioremap(UART0_PHYS_BASE, 0x100);
	if(!uart_base){
		pr_err("failed to ioremap UART0. Emergency dump disabled.\n");
	}
	pr_info("Initilaizing Watchdog Core-Dumper (Phase 1)...\n");
	/* Spawn and bind a heartbeat thread to every online CPU */
	for_each_online_cpu(cpu){
		call_single_data_t *csd = &per_cpu(crash_csd, cpu);
		csd->func = capture_cpu_state_ipi;
		csd->info = NULL;
		atomic64_set(&per_cpu(cpu_heartbeat, cpu), 0);
		tsk = kthread_create(heartbeat_worker, NULL, "wdog_beat/%d", cpu);
		if(IS_ERR(tsk)){
			pr_err("Failed to create kthread for CPU %d\n", cpu);
			return PTR_ERR(tsk);
		}

		/* Crucial: Lock this thread to the specific CPU */
		kthread_bind(tsk, cpu);
		per_cpu(heartbeat_thread, cpu) = tsk;
		wake_up_process(tsk);
	}

	for_each_online_cpu(cpu) {
		smp_call_function_single(cpu, start_local_timer_ipi, NULL, 1);
	}

	return 0;
}

static void __exit watchdog_exit(void){
	int cpu;
	//cancel timer before stopping threads to avoid race conditions
	debugfs_remove_recursive(fault_dir);
	for_each_online_cpu(cpu){
		hrtimer_cancel(&supervisor_timer);
	}
	for_each_online_cpu(cpu){
		if(per_cpu(heartbeat_thread, cpu)){
			kthread_stop(per_cpu(heartbeat_thread, cpu));
			per_cpu(heartbeat_thread, cpu) = NULL;
		}
	}

	if(uart_base){
		iounmap(uart_base);
	}
	pr_info("Watchdog unloaded.\n");
}

module_init(watchdog_init);
module_exit(watchdog_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Kernel Engineer");
MODULE_DESCRIPTION("Multi-Core Hardware Watchdog Engine");

