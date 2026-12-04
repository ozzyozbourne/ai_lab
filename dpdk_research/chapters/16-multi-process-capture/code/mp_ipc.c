/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * mp_ipc.c - Chapter 16: one binary, two roles.
 *
 * PRIMARY  (--proc-type=primary):
 *   - reserves memzone "ch16_shared" in hugepage memory and fills it in,
 *     including three pointers: one into DPDK memory (shareable), one to a
 *     malloc()ed buffer and one to a function (both NOT shareable);
 *   - registers the IPC action "ch16_ping" and answers each request;
 *   - waits until a secondary sets shared->done, then BROADCASTS the
 *     request "ch16_bye" to every secondary and prints how many answered.
 *
 * SECONDARY (--proc-type=secondary or auto):
 *   - finds the memzone by name, checks that the address is identical,
 *     and compares the three pointers with its own view;
 *   - writes into the memzone (the primary sees it, it is the same memory);
 *   - sends a synchronous request "ch16_ping" and prints the reply;
 *   - sends a request nobody handles, to show the timeout path;
 *   - registers "ch16_bye", sets shared->done and waits for the broadcast.
 *
 * Run (hugepages needed: a --no-huge primary cannot have secondaries):
 *   ./mp_ipc -l 0 -m 64 --no-pci --file-prefix=ch16-ipc --proc-type=primary &
 *   ./mp_ipc -l 1 --no-pci --file-prefix=ch16-ipc --proc-type=secondary
 *
 * "./mp_ipc <eal args> -- lockbug" makes the primary call
 * rte_eal_primary_proc_alive() on itself, which silently drops its config
 * lock (see mp_errors.sh for what happens next).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>
#include <unistd.h>
#include <time.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_lcore.h>
#include <rte_memzone.h>
#include <rte_malloc.h>
#include <rte_pause.h>
#include <rte_stdatomic.h>

#define MZ_NAME    "ch16_shared"
#define ACT_PING   "ch16_ping"
#define ACT_BYE    "ch16_bye"
#define ACT_NOBODY "ch16_nobody"   /* no process registers this one */

/* Everything here lives in hugepage memory, mapped at the same virtual
 * address in every process of the group. */
struct shared {
	char   text[64];
	void  *self;                 /* address of this struct, as the primary saw it */
	void  *dpdk_buf;             /* rte_malloc() memory: shareable */
	void  *heap_buf;             /* malloc() memory: private to the primary */
	void  *func;                 /* &on_ping in the primary: not portable */
	RTE_ATOMIC(uint32_t) pings;  /* requests served by the primary */
	RTE_ATOMIC(uint32_t) done;   /* set by the secondary when it is finished */
};

static struct shared *sh;
static volatile int bye_seen;
static int lock_bug;   /* app option "lockbug": demonstrate a real pitfall */

/* ---- IPC callbacks run in the "dpdk-mp-msg" control thread, not on an
 * lcore. Keep them short, do not malloc, and always reply to a request. */
static int on_ping(const struct rte_mp_msg *msg, const void *peer)
{
	struct rte_mp_msg reply;
	uint32_t n = rte_atomic_fetch_add_explicit(&sh->pings, 1,
			rte_memory_order_relaxed) + 1;

	memset(&reply, 0, sizeof(reply));
	snprintf(reply.name, sizeof(reply.name), "%s", ACT_PING);
	reply.len_param = snprintf((char *)reply.param, sizeof(reply.param),
			"pong #%u to '%.*s' from primary pid %d", n,
			msg->len_param, (const char *)msg->param, getpid()) + 1;
	return rte_mp_reply(&reply, peer);   /* peer = requester's socket path */
}

static int on_bye(const struct rte_mp_msg *msg, const void *peer)
{
	struct rte_mp_msg reply;

	printf("[S] got broadcast '%s': %s\n", msg->name, (const char *)msg->param);
	memset(&reply, 0, sizeof(reply));
	snprintf(reply.name, sizeof(reply.name), "%s", ACT_BYE);
	reply.len_param = snprintf((char *)reply.param, sizeof(reply.param),
			"bye from secondary pid %d", getpid()) + 1;
	bye_seen = 1;
	return rte_mp_reply(&reply, peer);
}

static void run_primary(void)
{
	const struct rte_memzone *mz;
	struct rte_mp_msg req;
	struct rte_mp_reply rep;
	struct timespec ts = { .tv_sec = 2 };
	int i;

	mz = rte_memzone_reserve(MZ_NAME, sizeof(*sh), SOCKET_ID_ANY, 0);
	if (mz == NULL)
		rte_exit(EXIT_FAILURE, "memzone_reserve: %s\n", rte_strerror(rte_errno));
	sh = mz->addr;
	memset(sh, 0, sizeof(*sh));
	snprintf(sh->text, sizeof(sh->text), "written by primary pid %d", getpid());
	sh->self = sh;
	sh->dpdk_buf = rte_malloc("ch16_buf", 64, 0);
	if (sh->dpdk_buf == NULL)
		rte_exit(EXIT_FAILURE, "rte_malloc failed\n");
	snprintf(sh->dpdk_buf, 64, "rte_malloc buffer of the primary");
	sh->heap_buf = malloc(64);
	if (sh->heap_buf == NULL)
		rte_exit(EXIT_FAILURE, "malloc failed\n");
	snprintf(sh->heap_buf, 64, "malloc buffer of the primary");
	sh->func = (void *)on_ping;

	printf("[P] pid %d memzone '%s' va=%p iova=0x%" PRIx64 " len=%zu\n",
	       getpid(), mz->name, mz->addr, mz->iova, mz->len);
	printf("[P] dpdk_buf=%p heap_buf=%p &on_ping=%p\n",
	       sh->dpdk_buf, sh->heap_buf, sh->func);
	if (lock_bug) {
		/* DON'T DO THIS: rte_eal_primary_proc_alive() opens and closes the
		 * config file. Closing ANY descriptor of a file drops ALL of this
		 * process's fcntl() locks on it, including the primary's own lock.
		 * A later --proc-type=auto process then becomes a second primary. */
		printf("[P] lockbug: rte_eal_primary_proc_alive() in the primary "
		       "returned %d and released our config lock\n",
		       rte_eal_primary_proc_alive(NULL));
	}

	if (rte_mp_action_register(ACT_PING, on_ping) < 0)
		rte_exit(EXIT_FAILURE, "action_register: %s\n", rte_strerror(rte_errno));
	printf("[P] action '%s' registered, waiting for a secondary...\n", ACT_PING);
	fflush(stdout);

	/* wait (max 15 s) until the secondary says it is done */
	for (i = 0; i < 1500 && !rte_atomic_load_explicit(&sh->done,
			rte_memory_order_acquire); i++)
		usleep(10 * 1000);

	printf("[P] memzone text now: '%s'\n", sh->text);

	/* A request sent by the PRIMARY goes to ALL secondaries. */
	memset(&req, 0, sizeof(req));
	snprintf(req.name, sizeof(req.name), "%s", ACT_BYE);
	req.len_param = snprintf((char *)req.param, sizeof(req.param),
			"primary is shutting down") + 1;
	if (rte_mp_request_sync(&req, &rep, &ts) == 0) {
		printf("[P] broadcast '%s': nb_sent=%d nb_received=%d\n",
		       ACT_BYE, rep.nb_sent, rep.nb_received);
		for (i = 0; i < rep.nb_received; i++)
			printf("[P]   reply %d: %s\n", i, (char *)rep.msgs[i].param);
		free(rep.msgs);              /* the caller frees the reply array */
	} else {
		printf("[P] broadcast failed: %s\n", rte_strerror(rte_errno));
	}
	usleep(300 * 1000);  /* let the secondary leave first */
	printf("[P] served %u ping(s), exiting\n",
	       rte_atomic_load_explicit(&sh->pings, rte_memory_order_relaxed));
	rte_mp_action_unregister(ACT_PING);
	free(sh->heap_buf);
	rte_free(sh->dpdk_buf);
}

static void run_secondary(void)
{
	const struct rte_memzone *mz;
	struct rte_mp_msg req;
	struct rte_mp_reply rep;
	struct timespec ts = { .tv_sec = 1 };
	struct timespec short_ts = { .tv_nsec = 300 * 1000 * 1000 };
	int i, ret;

	mz = rte_memzone_lookup(MZ_NAME);
	if (mz == NULL)
		rte_exit(EXIT_FAILURE, "memzone '%s' not found\n", MZ_NAME);
	sh = mz->addr;

	printf("[S] pid %d memzone '%s' va=%p (primary stored %p) -> %s\n",
	       getpid(), mz->name, mz->addr, sh->self,
	       mz->addr == sh->self ? "SAME address" : "DIFFERENT address");
	printf("[S] text: '%s'\n", sh->text);
	/* A pointer into DPDK memory works as-is in the secondary: */
	printf("[S] dpdk_buf %p -> '%s'\n", sh->dpdk_buf, (char *)sh->dpdk_buf);
	/* A malloc() pointer is only meaningful in the primary: do not touch it. */
	printf("[S] heap_buf %p is primary-private heap memory (not dereferenced)\n",
	       sh->heap_buf);
	printf("[S] &on_ping here=%p, primary stored %p -> %s\n",
	       (void *)on_ping, sh->func,
	       (void *)on_ping == sh->func ? "same (no ASLR?)" :
	       "DIFFERENT: function pointers are not shareable");
	printf("[S] primary alive: %d\n", rte_eal_primary_proc_alive(NULL));

	snprintf(sh->text, sizeof(sh->text), "overwritten by secondary pid %d",
		 getpid());

	/* 1) synchronous request to the primary (unicast) */
	for (i = 0; i < 2; i++) {
		memset(&req, 0, sizeof(req));
		snprintf(req.name, sizeof(req.name), "%s", ACT_PING);
		req.len_param = snprintf((char *)req.param, sizeof(req.param),
				"ping %d", i) + 1;
		ret = rte_mp_request_sync(&req, &rep, &ts);
		if (ret < 0) {
			/* rte_errno is only meaningful when the call failed */
			printf("[S] request failed: %s\n", rte_strerror(rte_errno));
		} else if (rep.nb_received != 1) {
			/* call succeeded but the reply is missing */
			printf("[S] request '%s': nb_sent=%d nb_received=%d (no reply)\n",
			       ACT_PING, rep.nb_sent, rep.nb_received);
		} else {
			printf("[S] request '%s': nb_sent=%d nb_received=%d reply='%s'\n",
			       ACT_PING, rep.nb_sent, rep.nb_received,
			       (char *)rep.msgs[0].param);
		}
		free(rep.msgs);   /* the caller always owns reply.msgs (may be NULL) */
	}

	/* 2) a request nobody answers: the primary logs "Cannot find action"
	 * and never replies, so we wait the full timeout. */
	memset(&req, 0, sizeof(req));
	snprintf(req.name, sizeof(req.name), "%s", ACT_NOBODY);
	if (rte_mp_request_sync(&req, &rep, &short_ts) < 0)
		printf("[S] request '%s': rte_errno=%d (%s), nb_sent=%d nb_received=%d\n",
		       ACT_NOBODY, rte_errno, rte_strerror(rte_errno),
		       rep.nb_sent, rep.nb_received);
	free(rep.msgs);   /* NULL here, free(NULL) is fine */

	/* 3) get ready for the primary's broadcast, then signal "done" */
	if (rte_mp_action_register(ACT_BYE, on_bye) < 0)
		rte_exit(EXIT_FAILURE, "register %s: %s\n", ACT_BYE,
			 rte_strerror(rte_errno));
	rte_atomic_store_explicit(&sh->done, 1, rte_memory_order_release);
	for (i = 0; i < 500 && !bye_seen; i++)
		usleep(10 * 1000);
	rte_mp_action_unregister(ACT_BYE);
	printf("[S] done\n");
}

int main(int argc, char **argv)
{
	int ret = rte_eal_init(argc, argv);

	if (ret < 0) {
		fprintf(stderr, "rte_eal_init failed: %s\n", rte_strerror(rte_errno));
		return 1;
	}
	argc -= ret;
	argv += ret;
	if (argc > 1 && strcmp(argv[1], "lockbug") == 0)
		lock_bug = 1;
	if (rte_eal_process_type() == RTE_PROC_PRIMARY)
		run_primary();
	else
		run_secondary();
	fflush(stdout);
	rte_eal_cleanup();
	return 0;
}
