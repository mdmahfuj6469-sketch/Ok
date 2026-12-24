// SPDX-License-Identifier: GPL-2.0
/*
 * SF_GROUPS_ACQUIRE: inject AID_INPUT (1004) + AID_INET (3003) into the
 * supplementary groups of the calling SurfaceFlinger process.
 */
#include "twt_internal.h"

#define TWT_AID_INPUT 1004
#define TWT_AID_INET  3003

static bool twt_gid_present(const struct group_info *gi, kgid_t gid)
{
	int i;

	for (i = 0; i < gi->ngroups; i++) {
		if (gid_eq(gi->gid[i], gid))
			return true;
	}
	return false;
}

static bool twt_caller_is_surfaceflinger(void)
{
	const struct cred *cred = current_cred();
	struct mm_struct *mm;
	bool ok = false;

	if (from_kuid(&init_user_ns, cred->uid) != 1000)
		return false;

	mm = current->mm;
	if (!mm)
		return false;

	down_read(&mm->mmap_sem);
	if (mm->exe_file && mm->exe_file->f_path.dentry) {
		const char *name = mm->exe_file->f_path.dentry->d_name.name;

		if (name && strcmp(name, "surfaceflinger") == 0)
			ok = true;
	}
	up_read(&mm->mmap_sem);
	return ok;
}

long twt_sf_ioctl(unsigned int nr, unsigned long arg)
{
	struct twt_sf_groups_req req;
	struct group_info *old;
	struct group_info *gi;
	kgid_t g_input = KGIDT_INIT(TWT_AID_INPUT);
	kgid_t g_inet = KGIDT_INIT(TWT_AID_INET);
	bool need_input, need_inet;
	int n, i, pos;
	int ret = 0;

	if (nr != TWT_NR_SF_GROUPS_ACQUIRE)
		return -ENOTTY;
	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;
	if (req.abi_version != TWT_SF_GROUPS_ABI_VERSION || req.reserved != 0)
		return -EINVAL;

	if (!twt_caller_is_surfaceflinger())
		return -EPERM;

	rcu_read_lock();
	old = get_group_info(current_cred()->group_info);
	rcu_read_unlock();

	need_input = !twt_gid_present(old, g_input);
	need_inet = !twt_gid_present(old, g_inet);
	n = old->ngroups + (need_input ? 1 : 0) + (need_inet ? 1 : 0);

	if (n > NGROUPS_MAX) {
		put_group_info(old);
		return -EINVAL;
	}

	gi = groups_alloc(n);
	if (!gi) {
		put_group_info(old);
		return -ENOMEM;
	}
	gi->ngroups = n;
	pos = 0;
	for (i = 0; i < old->ngroups; i++)
		gi->gid[pos++] = old->gid[i];
	if (need_input)
		gi->gid[pos++] = g_input;
	if (need_inet)
		gi->gid[pos++] = g_inet;

	put_group_info(old);

	ret = set_current_groups(gi);
	if (ret) {
		put_group_info(gi);
		return ret;
	}
	put_group_info(gi);

	req.out_present = 0;
	req.out_added = 0;
	if (need_input) {
		req.out_added |= TWT_SF_GROUP_INPUT;
		req.out_present |= TWT_SF_GROUP_INPUT;
	}
	if (need_inet) {
		req.out_added |= TWT_SF_GROUP_INET;
		req.out_present |= TWT_SF_GROUP_INET;
	}

	rcu_read_lock();
	{
		const struct group_info *now = current_cred()->group_info;

		if (twt_gid_present(now, g_input))
			req.out_present |= TWT_SF_GROUP_INPUT;
		if (twt_gid_present(now, g_inet))
			req.out_present |= TWT_SF_GROUP_INET;
		req.out_group_count = (__u32)now->ngroups;
	}
	rcu_read_unlock();
	req.reserved = 0;
	req.out_reserved[0] = 0;
	req.out_reserved[1] = 0;
	req.out_reserved[2] = 0;

	if (copy_to_user((void __user *)arg, &req, sizeof(req)))
		return -EFAULT;
	return 0;
}

void twt_sf_module_exit(void)
{
}
