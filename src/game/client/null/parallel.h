// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#ifndef GAME_CLIENT_NULL_PARALLEL_H
#define GAME_CLIENT_NULL_PARALLEL_H

#include "sim.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

/**
 * A fork-join worker pool for the god-mode search, plus the per-worker simulations
 * it drives.
 *
 * The search evaluates many independent candidate moves, each a rollout on its own
 * copy of the world. Those rollouts are the frame cost that a crowded fight spends,
 * and they do not depend on one another, so they are split across the cores and
 * joined WITHIN the same tick. That is the one way to use the cores that changes
 * nothing about the decision: the same moves are simulated with the same physics and
 * the winner is chosen from the same verdicts — it is only computed on N cores rather
 * than one. No result is carried to a later tick, so a last-moment rescue keeps its
 * exact timing; the only thing that changes is that Think() finishes sooner.
 *
 * Safety rests on one invariant: during a parallel run, worker i touches ONLY
 * simulation i. Each simulation's mutable worlds are therefore only ever ticked on a
 * single thread at a time, and the per-thread entity pool (game/alloc.h) needs no
 * lock. Worker 0 is the calling (main) thread and uses the caller's own simulation.
 *
 * There is one shared instance (NullParallel()), because the god-mode searches run
 * one at a time — the main tee's, then the dummy's, then fly mode — so a single pool
 * of threads and worker simulations serves them all and keeps the memory bounded.
 */
class CNullParallel
{
public:
	// Upper bound on total workers (including the main thread). Bounds the memory the
	// worker simulations take and the seed copies a search makes; a search rarely has
	// enough independent moves to want more than this.
	enum
	{
		MAX_WORKERS = 16
	};

	~CNullParallel();

	/** Spawn the worker threads once. Idempotent; picks a width from the hardware. */
	void Init();

	/** Stop and join the worker threads. */
	void Shutdown();

	/** Total workers, main thread included. 1 means "no parallelism, run inline". */
	int Count() const { return m_NumThreads; }

	/**
	 * A worker's own simulation, for a parallel search to drive. Index 0 is the
	 * caller's simulation (never one of these); 1..Count()-1 map here as 0..Count()-2.
	 */
	CNullSim *WorkerSim(int Index) { return &m_vWorkerSims[Index]; }

	/**
	 * Invoke fn(worker, index) for every index in [0, NumItems) across `Workers`
	 * participants — worker 0 is the calling thread, 1..Workers-1 are worker threads —
	 * returning only once every item is done. Items are pulled dynamically (each worker
	 * grabs the next one as it frees up), so a worker that finishes a cheap rollout
	 * immediately takes more and no core sits idle while another grinds. fn must touch
	 * only state private to `worker` (its own simulation) and the output slot for
	 * `index`, which is what keeps the run lock-free.
	 *
	 * Workers is clamped to [1, Count()]. A value of 1 runs everything inline.
	 */
	// Opportunistic jobs still run to completion. Once the queue is empty
	// they only wait for workers that actually entered the current run.
	void Run(int NumItems, int Workers, const std::function<void(int Worker, int Index)> &fn, bool Opportunistic = false);

private:
	void WorkerLoop(int WorkerId);

	int m_NumThreads = 1;
	bool m_Started = false;

	std::vector<std::thread> m_vThreads; // Count()-1 workers
	std::vector<CNullSim> m_vWorkerSims; // Count()-1 worker simulations

	std::mutex m_Mutex;
	std::array<std::condition_variable, MAX_WORKERS - 1> m_aCvStart;
	std::condition_variable m_CvDone;
	const std::function<void(int, int)> *m_pFn = nullptr;
	int m_NumItems = 0;
	int m_ActiveWorkers = 0; // how many workers this run uses (participants beyond this skip it)
	std::atomic<int> m_NextItem{0}; // the next item any worker may claim
	unsigned long long m_Generation = 0; // bumped per Run so a worker knows there is new work
	bool m_Opportunistic = false;
	int m_Pending = 0; // participating worker threads still running
	bool m_Shutdown = false;
};

/** The one shared pool. Lazily initialised on first use. */
CNullParallel &NullParallel();

#endif
