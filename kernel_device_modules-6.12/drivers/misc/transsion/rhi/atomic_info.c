// SPDX-License-Identifier: GPL-2.0-only
/* X6833B: read-only V908 filesystem and storage GC report. */
#include <linux/f2fs_fs.h>
#include <linux/fs.h>
#include <linux/ioprio.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/namei.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/unicode.h>

#include <fs/f2fs/f2fs.h>
#include <fs/f2fs/segment.h>
#include "tran_rhi.h"

struct atomic_sample {
	int urgent_high_seg;
	int fs_free_rom;
	int undiscard_blks;
	int fs_fg_gc;
	int disk_fg_gc;
	int fs_fragment_score;
};

static struct proc_dir_entry *atomic_dir;

/* The vendor counter is in filesystem blocks. Avoid the 32-bit overflow in
 * (fragmented * 100) on large volumes. Reserved sections can make the number
 * of entirely free blocks larger than the user-visible free space.
 */
static int fragment_score(u64 free_blocks, u64 whole)
{
	if (free_blocks <= whole)
		return 0;
	return div64_u64((free_blocks - whole) * 100, free_blocks);
}

static void collect_sample(struct atomic_sample *s)
{
	struct discard_cmd_control *dcc;
	struct f2fs_sb_info *sbi;
	struct super_block *sb;
	struct path path;
	u64 user, valid, whole;

	/* Pin the mount for the duration of the sample. An absent or non-F2FS
	 * /data produces a zero record, including during recovery startup.
	 * This needs neither an open data file nor a /data/vendor marker.
	 */
	if (kern_path("/data", LOOKUP_DIRECTORY | LOOKUP_NO_SYMLINKS, &path))
		return;
	sb = path.dentry->d_sb;
	if (sb->s_magic != F2FS_SUPER_MAGIC || strcmp(sb->s_type->name, "f2fs") ||
	    path.dentry != sb->s_root || !down_read_trylock(&sb->s_umount))
		goto out;
	sbi = F2FS_SB(sb);
	if (!sbi || sbi->sb != sb || !SM_I(sbi) || !FREE_I(sbi) || !DIRTY_I(sbi))
		goto unlock;

	spin_lock(&sbi->stat_lock);
	user = sbi->user_block_count;
	valid = valid_user_blocks(sbi);
	spin_unlock(&sbi->stat_lock);
	s->fs_free_rom = user > valid ? min_t(u64, user - valid, INT_MAX) : 0;
	whole = (u64)READ_ONCE(FREE_I(sbi)->free_segments) +
		READ_ONCE(DIRTY_I(sbi)->nr_dirty[PRE]);
	s->fs_fragment_score = fragment_score(s->fs_free_rom, whole * BLKS_PER_SEG(sbi));
	s->urgent_high_seg = READ_ONCE(sbi->gc_reclaimed_segs[GC_URGENT_HIGH]);
	dcc = SM_I(sbi)->dcc_info;
	if (dcc)
		s->undiscard_blks = READ_ONCE(dcc->undiscard_blks);
#ifdef CONFIG_F2FS_STAT_FS
	/* 5.10 stored all calls and background calls. 6.12 counts foreground
	 * calls separately, as exported by gc_foreground_calls in sysfs.
	 */
	if (F2FS_STAT(sbi))
		s->fs_fg_gc = READ_ONCE(F2FS_STAT(sbi)->gc_call_count[FOREGROUND]);
#endif
	s->disk_fg_gc = get_total_gc_count();
unlock:
	up_read(&sb->s_umount);
out:
	path_put(&path);
}

static int atomicinfo_show(struct seq_file *seq, void *unused)
{
	struct atomic_sample s = {};

	collect_sample(&s);
	seq_printf(seq, "urgent_high_seg=%d\nfs_free_rom=%d\nundiscard_blks=%d\n",
		   s.urgent_high_seg, s.fs_free_rom, s.undiscard_blks);
	seq_printf(seq, "fs_fg_gc=%d\ndisk_fg_gc=%d\nfs_fragment_score=%d\n",
		   s.fs_fg_gc, s.disk_fg_gc, s.fs_fragment_score);
	return 0;
}

static int atomicinfo_upload(struct seq_file *seq, void *unused)
{
	struct atomic_sample s = {};

	collect_sample(&s);
	seq_printf(seq, "%d,%d,%d,%d,%d,%d", s.urgent_high_seg, s.fs_free_rom,
		   s.undiscard_blks, s.fs_fg_gc, s.disk_fg_gc, s.fs_fragment_score);
	return 0;
}

static int __init atomic_info_init(void)
{
	atomic_dir = proc_mkdir("tran_atomicinfo", NULL);
	if (!atomic_dir)
		return -ENOMEM;
	if (!proc_create_single("atomicinfo_show", 0444, atomic_dir, atomicinfo_show) ||
	    !proc_create_single("atomicinfo_upload", 0444, atomic_dir, atomicinfo_upload)) {
		proc_remove(atomic_dir);
		return -ENOMEM;
	}
	return 0;
}

static void __exit atomic_info_exit(void)
{
	proc_remove(atomic_dir);
}

module_init(atomic_info_init);
module_exit(atomic_info_exit);

MODULE_DESCRIPTION("Transsion X6833B F2FS storage statistics");
MODULE_LICENSE("GPL");
