typedef int spinlock_t;
extern int t_lock_depth;
static inline void spin_lock(spinlock_t *l) { (void)l; t_lock_depth++; }
static inline void spin_unlock(spinlock_t *l) { (void)l; t_lock_depth--; }
