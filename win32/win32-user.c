/*
 * Copyright (c) 2026 Johnny Shaw
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF MIND, USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING
 * OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * Users, groups and file ownership. A SID maps to an id held in
 * uid_t/gid_t by Cygwin's scheme, so ids match id -u in Git Bash, Cygwin
 * and MSYS2 (win32_sid_id); SIDs it cannot place without asking a domain
 * controller get a 31-bit hash. No account is uid 0: tmux's default
 * access for root never applies, and SYSTEM, like anyone else, needs
 * server-access. A table remembers the SIDs seen so ids can be turned
 * back into accounts. File modes are derived from the owner and DACL:
 * group and other bits reflect access granted to any SID other than the
 * owner and LocalSystem, which is what tmux's permission checks ask.
 */

#include <sys/types.h>
#include <sys/stat.h>

#include <aclapi.h>
#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <ntsecapi.h>
#include <sddl.h>
#include <string.h>
#include <unistd.h>

#include "tmux.h"
#include "win32.h"

struct user_id {
	uid_t	 id;
	PSID	 sid;
};

static struct user_id	*user_ids;
static u_int		 user_nids;
static SRWLOCK		 user_lock = SRWLOCK_INIT;

/*
 * The domain part (all but the last subauthority) of the machine's account
 * domain SID or, for primary, its primary domain's SID; NULL if none.
 */
static PSID
user_domain_sid(int primary)
{
	static PSID			 sids[2];
	static int			 done[2];
	LSA_OBJECT_ATTRIBUTES		 attr;
	LSA_HANDLE			 policy;
	POLICY_ACCOUNT_DOMAIN_INFO	*account;
	POLICY_PRIMARY_DOMAIN_INFO	*domain;
	PSID				 sid = NULL;
	void				*info;
	DWORD				 len;

	if (done[primary])
		return (sids[primary]);
	done[primary] = 1;
	memset(&attr, 0, sizeof attr);
	if (LsaOpenPolicy(NULL, &attr, POLICY_VIEW_LOCAL_INFORMATION,
	    &policy) != 0)
		return (NULL);
	if (LsaQueryInformationPolicy(policy, primary ?
	    PolicyPrimaryDomainInformation : PolicyAccountDomainInformation,
	    &info) == 0) {
		if (primary) {
			domain = info;
			sid = domain->Sid;
		} else {
			account = info;
			sid = account->DomainSid;
		}
		if (sid != NULL && IsValidSid(sid)) {
			len = GetLengthSid(sid);
			sids[primary] = xmalloc(len);
			CopySid(len, sids[primary], sid);
		}
		LsaFreeMemory(info);
	}
	LsaClose(policy);
	return (sids[primary]);
}

/* Is sid the domain SID dom plus one RID? */
static int
user_in_domain(PSID sid, PSID dom)
{
	UCHAR	n, i;

	if (dom == NULL)
		return (0);
	n = *GetSidSubAuthorityCount(dom);
	if (*GetSidSubAuthorityCount(sid) != n + 1 ||
	    memcmp(GetSidIdentifierAuthority(sid),
	    GetSidIdentifierAuthority(dom), sizeof (SID_IDENTIFIER_AUTHORITY))
	    != 0)
		return (0);
	for (i = 0; i < n; i++) {
		if (*GetSidSubAuthority(sid, i) != *GetSidSubAuthority(dom, i))
			return (0);
	}
	return (1);
}

/*
 * Cygwin's id for a SID ("POSIX accounts, permission, and security" in the
 * Cygwin manual; checked against mkpasswd and mkgroup), or -1 if it needs
 * a domain controller (trusted domains) or has no rule.
 */
static uid_t
user_cygwin_id(PSID sid)
{
	SID_IDENTIFIER_AUTHORITY	*auth;
	UCHAR				 n;
	DWORD				 a, s0, last;

	auth = GetSidIdentifierAuthority(sid);
	if (auth->Value[0] != 0 || auth->Value[1] != 0 ||
	    auth->Value[2] != 0 || auth->Value[3] != 0)
		return ((uid_t)-1);
	a = ((DWORD)auth->Value[4] << 8) | auth->Value[5];
	n = *GetSidSubAuthorityCount(sid);
	if (n == 0)
		return ((uid_t)-1);
	s0 = *GetSidSubAuthority(sid, 0);
	last = *GetSidSubAuthority(sid, n - 1);

	if (a == 5) {
		if (n == 1)
			return (s0);			/* S-1-5-18: 18 */
		if (s0 == 32 && n == 2)
			return (last);			/* BUILTIN: RID */
		if (s0 == 21) {
			if (user_in_domain(sid, user_domain_sid(0)))
				return (0x30000 + last);
			if (user_in_domain(sid, user_domain_sid(1)))
				return (0x100000 + last);
			return ((uid_t)-1);
		}
		if (s0 == 80)
			return (0x50000 + (last & 0xffff));	/* NT SERVICE */
		if (n == 2)
			return (0x1000 * s0 + last);
		return ((uid_t)-1);
	}
	if (a == 16 && n == 1)
		return (0x60000 + s0);		/* mandatory label */
	if (n == 1 && a < 256 && s0 < 256)
		return (0x10000 + 0x100 * a + s0);
	return ((uid_t)-1);
}

static int
user_is_system(PSID sid)
{
	SID_IDENTIFIER_AUTHORITY	 nt = SECURITY_NT_AUTHORITY;
	PSID				 system;
	int				 equal;

	if (!AllocateAndInitializeSid(&nt, 1, SECURITY_LOCAL_SYSTEM_RID,
	    0, 0, 0, 0, 0, 0, 0, &system))
		return (0);
	equal = EqualSid(sid, system);
	FreeSid(system);
	return (equal);
}

uid_t
win32_sid_id(PSID sid)
{
	const u_char	*cp = sid;
	DWORD		 len, i;
	uint32_t	 hash = 2166136261U;
	uid_t		 id;
	PSID		 copy;

	if (sid == NULL || !IsValidSid(sid))
		return ((uid_t)-1);
	if ((id = user_cygwin_id(sid)) == (uid_t)-1) {
		len = GetLengthSid(sid);
		for (i = 0; i < len; i++) {
			hash ^= cp[i];
			hash *= 16777619U;
		}
		id = hash & 0x7fffffff;
		if (id == 0)
			id = 1;
	}

	AcquireSRWLockExclusive(&user_lock);
	for (i = 0; i < user_nids; i++) {
		if (user_ids[i].id == id)
			break;
	}
	if (i == user_nids) {
		len = GetLengthSid(sid);
		copy = xmalloc(len);
		CopySid(len, copy, sid);
		user_ids = xreallocarray(user_ids, user_nids + 1,
		    sizeof *user_ids);
		user_ids[user_nids].id = id;
		user_ids[user_nids].sid = copy;
		user_nids++;
	}
	ReleaseSRWLockExclusive(&user_lock);
	return (id);
}

PSID
win32_id_sid(uid_t id)
{
	PSID	sid = NULL;
	u_int	i;

	AcquireSRWLockShared(&user_lock);
	for (i = 0; i < user_nids; i++) {
		if (user_ids[i].id == id) {
			sid = user_ids[i].sid;
			break;
		}
	}
	ReleaseSRWLockShared(&user_lock);
	return (sid);
}

static void *
token_info(HANDLE token, TOKEN_INFORMATION_CLASS class)
{
	DWORD	 len = 0;
	void	*info;

	GetTokenInformation(token, class, NULL, 0, &len);
	if (len == 0)
		return (NULL);
	info = xmalloc(len);
	if (!GetTokenInformation(token, class, info, len, &len)) {
		free(info);
		return (NULL);
	}
	return (info);
}

int
win32_token_ids(HANDLE token, uid_t *uid, gid_t *gid)
{
	TOKEN_USER		*user;
	TOKEN_PRIMARY_GROUP	*group;

	if ((user = token_info(token, TokenUser)) == NULL) {
		win32_set_errno_win();
		return (-1);
	}
	if ((group = token_info(token, TokenPrimaryGroup)) == NULL) {
		win32_set_errno_win();
		free(user);
		return (-1);
	}
	if (uid != NULL)
		*uid = win32_sid_id(user->User.Sid);
	if (gid != NULL)
		*gid = win32_sid_id(group->PrimaryGroup);
	free(group);
	free(user);
	return (0);
}

static void
user_self(uid_t *uid, gid_t *gid)
{
	static int	 done;
	static uid_t	 self_uid;
	static gid_t	 self_gid;
	HANDLE		 token;

	if (!done) {
		if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY,
		    &token))
			fatalx("OpenProcessToken failed");
		if (win32_token_ids(token, &self_uid, &self_gid) != 0)
			fatalx("GetTokenInformation failed");
		CloseHandle(token);
		done = 1;
	}
	if (uid != NULL)
		*uid = self_uid;
	if (gid != NULL)
		*gid = self_gid;
}

static void
user_grant(HANDLE object, PSID sid, DWORD access)
{
	PSECURITY_DESCRIPTOR	 sd;
	PACL			 dacl, new;
	EXPLICIT_ACCESS_W	 ea;

	if (GetSecurityInfo(object, SE_KERNEL_OBJECT,
	    DACL_SECURITY_INFORMATION, NULL, NULL, &dacl, NULL,
	    &sd) != ERROR_SUCCESS)
		return;
	memset(&ea, 0, sizeof ea);
	ea.grfAccessPermissions = access;
	ea.grfAccessMode = GRANT_ACCESS;
	ea.grfInheritance = NO_INHERITANCE;
	ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
	ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
	ea.Trustee.ptstrName = sid;
	if (SetEntriesInAclW(1, &ea, dacl, &new) == ERROR_SUCCESS) {
		SetSecurityInfo(object, SE_KERNEL_OBJECT,
		    DACL_SECURITY_INFORMATION, NULL, NULL, new, NULL);
		LocalFree(new);
	}
	LocalFree(sd);
}

/*
 * Let the user's own processes query this one if it is elevated. An
 * elevated token's default DACL grants Administrators, SYSTEM and its logon
 * session only, so an unelevated server of the same user in another logon
 * session (this client over SSH) could not open the process or its token
 * for getpeereid and refused the client. Query rights only: no duplicate,
 * impersonate or write access.
 */
void
win32_grant_self_query(void)
{
	HANDLE			 token;
	TOKEN_ELEVATION		 elevation;
	TOKEN_USER		*user;
	DWORD			 len;

	if (!OpenProcessToken(GetCurrentProcess(),
	    TOKEN_QUERY|READ_CONTROL|WRITE_DAC, &token))
		return;
	if (GetTokenInformation(token, TokenElevation, &elevation,
	    sizeof elevation, &len) && elevation.TokenIsElevated &&
	    (user = token_info(token, TokenUser)) != NULL) {
		user_grant(GetCurrentProcess(), user->User.Sid,
		    PROCESS_QUERY_LIMITED_INFORMATION);
		user_grant(token, user->User.Sid, TOKEN_QUERY);
		free(user);
	}
	CloseHandle(token);
}

uid_t
getuid(void)
{
	uid_t	uid;

	user_self(&uid, NULL);
	return (uid);
}

uid_t
geteuid(void)
{
	return (getuid());
}

gid_t
getgid(void)
{
	gid_t	gid;

	user_self(NULL, &gid);
	return (gid);
}

gid_t
getegid(void)
{
	return (getgid());
}

static int
user_lookup_sid(PSID sid, char *name, DWORD namesize)
{
	char		domain[256];
	DWORD		domainsize = sizeof domain;
	SID_NAME_USE	use;

	return (LookupAccountSidA(NULL, sid, name, &namesize, domain,
	    &domainsize, &use));
}

static PSID
user_lookup_name(const char *name)
{
	static u_char	buf[SECURITY_MAX_SID_SIZE];
	char		domain[256];
	DWORD		size = sizeof buf, domainsize = sizeof domain;
	SID_NAME_USE	use;

	if (!LookupAccountNameA(NULL, name, buf, &size, domain, &domainsize,
	    &use))
		return (NULL);
	return (buf);
}

struct passwd *
getpwuid(uid_t uid)
{
	static struct passwd	 pw;
	static char		 name[256], dir[MAX_PATH], passwd[] = "*";
	static char		 empty[] = "";
	PSID			 sid;
	const char		*profile;

	getuid();
	sid = win32_id_sid(uid);
	if (sid == NULL || !user_lookup_sid(sid, name, sizeof name)) {
		errno = ENOENT;
		return (NULL);
	}
	memset(&pw, 0, sizeof pw);
	pw.pw_name = name;
	pw.pw_passwd = passwd;
	pw.pw_uid = uid;
	pw.pw_gid = (uid == getuid()) ? getgid() : (gid_t)-1;
	pw.pw_gecos = name;
	pw.pw_dir = empty;
	pw.pw_shell = (char *)win32_login_shell();
	if (uid == getuid()) {
		/* USERPROFILE first, as other Windows programs use it. */
		if ((profile = getenv("USERPROFILE")) == NULL)
			profile = win32_profile_dir();
		if (profile != NULL) {
			strlcpy(dir, profile, sizeof dir);
			win32_slashes(dir);
			pw.pw_dir = dir;
		}
	}
	return (&pw);
}

struct passwd *
getpwnam(const char *name)
{
	PSID	sid;

	if ((sid = user_lookup_name(name)) == NULL) {
		errno = ENOENT;
		return (NULL);
	}
	return (getpwuid(win32_sid_id(sid)));
}

struct group *
getgrgid(gid_t gid)
{
	static struct group	 gr;
	static char		 name[256], passwd[] = "*";
	static char		*members[] = { NULL };
	PSID			 sid;

	if ((sid = win32_id_sid(gid)) == NULL ||
	    !user_lookup_sid(sid, name, sizeof name)) {
		errno = ENOENT;
		return (NULL);
	}
	memset(&gr, 0, sizeof gr);
	gr.gr_name = name;
	gr.gr_passwd = passwd;
	gr.gr_gid = gid;
	gr.gr_mem = members;
	return (&gr);
}

struct group *
getgrnam(const char *name)
{
	PSID	sid;

	if ((sid = user_lookup_name(name)) == NULL) {
		errno = ENOENT;
		return (NULL);
	}
	return (getgrgid(win32_sid_id(sid)));
}

/* Owner-relative access bits for one ACE's mask. */
static mode_t
user_mask_bits(ACCESS_MASK mask)
{
	mode_t	bits = 0;

	if (mask & (GENERIC_ALL|GENERIC_READ|FILE_READ_DATA))
		bits |= 04;
	if (mask & (GENERIC_ALL|GENERIC_WRITE|FILE_WRITE_DATA|
	    FILE_APPEND_DATA))
		bits |= 02;
	if (mask & (GENERIC_ALL|GENERIC_EXECUTE|FILE_EXECUTE))
		bits |= 01;
	return (bits);
}

static void
user_file_security(PSECURITY_DESCRIPTOR sd, PSID owner, PSID group, PACL dacl,
    struct stat *sb)
{
	ACL_SIZE_INFORMATION	 info;
	ACE_HEADER		*ace;
	ACCESS_ALLOWED_ACE	*allowed;
	mode_t			 others = 0;
	DWORD			 i;

	sb->st_uid = win32_sid_id(owner);
	sb->st_gid = win32_sid_id(group);
	sb->st_mode &= ~(S_IRWXG|S_IRWXO);

	if (dacl == NULL)
		others = 07;
	else if (GetAclInformation(dacl, &info, sizeof info,
	    AclSizeInformation)) {
		for (i = 0; i < info.AceCount; i++) {
			if (!GetAce(dacl, i, (void **)&ace))
				continue;
			if (ace->AceType != ACCESS_ALLOWED_ACE_TYPE)
				continue;
			if (ace->AceFlags & INHERIT_ONLY_ACE)
				continue;
			allowed = (ACCESS_ALLOWED_ACE *)ace;
			if (EqualSid(&allowed->SidStart, owner) ||
			    user_is_system(&allowed->SidStart))
				continue;
			others |= user_mask_bits(allowed->Mask);
		}
	}
	sb->st_mode |= (others << 3) | others;
}

static int
user_stat_security(const char *path, HANDLE h, struct stat *sb)
{
	PSECURITY_DESCRIPTOR	sd = NULL;
	PSID			owner = NULL, group = NULL;
	PACL			dacl = NULL;
	DWORD			error;
	SECURITY_INFORMATION	si;

	si = OWNER_SECURITY_INFORMATION|GROUP_SECURITY_INFORMATION|
	    DACL_SECURITY_INFORMATION;
	if (h != NULL)
		error = GetSecurityInfo(h, SE_FILE_OBJECT, si, &owner, &group,
		    &dacl, NULL, &sd);
	else
		error = GetNamedSecurityInfoA(path, SE_FILE_OBJECT, si, &owner,
		    &group, &dacl, NULL, &sd);
	if (error != ERROR_SUCCESS) {
		/* No security information (FAT, devices): owned by us. */
		sb->st_uid = getuid();
		sb->st_gid = getgid();
		return (0);
	}
	user_file_security(sd, owner, group, dacl, sb);
	LocalFree(sd);
	return (0);
}

static void
user_copy_stat(const struct _stat64 *crt, struct stat *sb)
{
	memset(sb, 0, sizeof *sb);
	sb->st_dev = crt->st_dev;
	sb->st_ino = crt->st_ino;
	sb->st_mode = crt->st_mode;
	sb->st_nlink = crt->st_nlink;
	sb->st_rdev = crt->st_rdev;
	sb->st_size = crt->st_size;
	sb->st_atime = crt->st_atime;
	sb->st_mtime = crt->st_mtime;
	sb->st_ctime = crt->st_ctime;
}

int
win32_stat(const char *path, struct stat *sb)
{
	struct _stat64	crt;
	DWORD		attributes;
	char		buf[PATH_MAX];

	path = win32_path(path, buf, sizeof buf);
	if (_stat64(path, &crt) == 0)
		user_copy_stat(&crt, sb);
	else {
		/* The CRT cannot stat an AF_UNIX socket's reparse point. */
		attributes = GetFileAttributesA(path);
		if (attributes == INVALID_FILE_ATTRIBUTES ||
		    (~attributes & FILE_ATTRIBUTE_REPARSE_POINT))
			return (-1);
		memset(sb, 0, sizeof *sb);
		sb->st_mode = S_IFSOCK|S_IRUSR|S_IWUSR;
		sb->st_nlink = 1;
	}
	return (user_stat_security(path, NULL, sb));
}

int
win32_fstat(int fd, struct stat *sb)
{
	struct _stat64	crt;
	HANDLE		h;

	if (win32_fd_is_socket(fd)) {
		memset(sb, 0, sizeof *sb);
		sb->st_mode = S_IFSOCK|S_IRUSR|S_IWUSR;
		sb->st_uid = getuid();
		sb->st_gid = getgid();
		return (0);
	}
	if (_fstat64(fd, &crt) != 0)
		return (-1);
	user_copy_stat(&crt, sb);
	h = (HANDLE)_get_osfhandle(fd);
	if (h == INVALID_HANDLE_VALUE || GetFileType(h) != FILE_TYPE_DISK) {
		sb->st_uid = getuid();
		sb->st_gid = getgid();
		return (0);
	}
	return (user_stat_security(NULL, h, sb));
}

int
lstat(const char *path, struct stat *sb)
{
	return (win32_stat(path, sb));
}

/*
 * Build a protected DACL granting full access to the current user and
 * LocalSystem only (mode 0700 plus root), inherited by children of a
 * directory. The user is made owner, so an elevated process does not leave
 * the Administrators group owning it.
 */
static int
user_private_sd(SECURITY_DESCRIPTOR *sd, PACL *dacl, int dir)
{
	SID_IDENTIFIER_AUTHORITY	 nt = SECURITY_NT_AUTHORITY;
	PSID				 self, system;
	DWORD				 len, flags;

	self = win32_id_sid(getuid());
	if (!AllocateAndInitializeSid(&nt, 1, SECURITY_LOCAL_SYSTEM_RID,
	    0, 0, 0, 0, 0, 0, 0, &system))
		return (-1);
	len = sizeof(ACL) + 2 * sizeof(ACCESS_ALLOWED_ACE) +
	    GetLengthSid(self) + GetLengthSid(system);
	*dacl = xmalloc(len);
	flags = dir ? (OBJECT_INHERIT_ACE|CONTAINER_INHERIT_ACE) : 0;
	if (!InitializeAcl(*dacl, len, ACL_REVISION) ||
	    !AddAccessAllowedAceEx(*dacl, ACL_REVISION, flags,
	    FILE_ALL_ACCESS, self) ||
	    !AddAccessAllowedAceEx(*dacl, ACL_REVISION, flags,
	    FILE_ALL_ACCESS, system) ||
	    !InitializeSecurityDescriptor(sd, SECURITY_DESCRIPTOR_REVISION) ||
	    !SetSecurityDescriptorOwner(sd, self, FALSE) ||
	    !SetSecurityDescriptorDacl(sd, TRUE, *dacl, FALSE) ||
	    !SetSecurityDescriptorControl(sd, SE_DACL_PROTECTED,
	    SE_DACL_PROTECTED)) {
		FreeSid(system);
		free(*dacl);
		return (-1);
	}
	FreeSid(system);
	return (0);
}

int
win32_protect_path(const char *path, int dir)
{
	SECURITY_DESCRIPTOR	sd;
	PACL			dacl;
	DWORD			error;
	PSID			self;
	char			buf[PATH_MAX];

	path = win32_path(path, buf, sizeof buf);
	if (user_private_sd(&sd, &dacl, dir) != 0) {
		win32_set_errno_win();
		return (-1);
	}
	self = win32_id_sid(getuid());
	error = SetNamedSecurityInfoA((char *)path, SE_FILE_OBJECT,
	    OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION|
	    PROTECTED_DACL_SECURITY_INFORMATION, self, NULL, dacl, NULL);
	free(dacl);
	if (error != ERROR_SUCCESS) {
		errno = win32_errno_from_win(error);
		return (-1);
	}
	return (0);
}

int
mkdir(const char *path, mode_t mode)
{
	SECURITY_ATTRIBUTES	 sa, *sap = NULL;
	SECURITY_DESCRIPTOR	 sd;
	PACL			 dacl = NULL;
	BOOL			 ok;
	char			 buf[PATH_MAX];

	path = win32_path(path, buf, sizeof buf);
	if ((mode & (S_IRWXG|S_IRWXO)) == 0) {
		if (user_private_sd(&sd, &dacl, 1) != 0) {
			win32_set_errno_win();
			return (-1);
		}
		sa.nLength = sizeof sa;
		sa.lpSecurityDescriptor = &sd;
		sa.bInheritHandle = FALSE;
		sap = &sa;
	}
	ok = CreateDirectoryA(path, sap);
	if (!ok)
		win32_set_errno_win();
	free(dacl);
	return (ok ? 0 : -1);
}

int
chmod(const char *path, mode_t mode)
{
	DWORD	attributes;
	char	buf[PATH_MAX];

	path = win32_path(path, buf, sizeof buf);
	if ((attributes = GetFileAttributesA(path)) ==
	    INVALID_FILE_ATTRIBUTES) {
		win32_set_errno_win();
		return (-1);
	}
	if ((mode & (S_IRWXG|S_IRWXO)) == 0 &&
	    win32_protect_path(path, !!(attributes &
	    FILE_ATTRIBUTE_DIRECTORY)) != 0)
		return (-1);
	if (~attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
		if (mode & S_IWUSR)
			attributes &= ~FILE_ATTRIBUTE_READONLY;
		else
			attributes |= FILE_ATTRIBUTE_READONLY;
		SetFileAttributesA(path, attributes);
	}
	return (0);
}

int
fchmod(int fd, mode_t mode)
{
	return (0);
}
