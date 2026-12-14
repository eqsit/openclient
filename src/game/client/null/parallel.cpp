// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#include "parallel.h"

#include <algorithm>

CNullParallel &NullParallel()
{
	static CNullParallel s_Instance;
	return s_Instance;
}

CNullParallel::~CNullParallel()
{
	Shutdown();
}

void CNullParallel::Init()
{
	if(m_Started)
		return;
	m_Started = true;

	// One thread per core, main thread included, clamped to the pool's width. A
	// value of 0 from the runtime (unknown) falls back to something conservative.
	unsigned Hw = std::thread::hardware_concurrency();
	if(Hw == 0)
		Hw = 4;
	m_NumThreads = std::clamp((int)Hw, 1, (int)MAX_WORKERS);

	// One worker simulation and one thread per non-main worker. Reserve first so the
	// simulations never move in memory after a thread has taken a pointer to one.
	const int Workers = m_NumThreads - 1;
	m_vWorkerSims.resize(Workers);
	m_vThreads.reserve(Workers);
	for(int i = 0; i < Workers; i++)
		m_vThreads.emplace_back([this, i] { WorkerLoop(i + 1); });
}

void CNullParallel::Shutdown()
{
	if(!m_Started)
		return;
	{
		std::unique_lock<std::mutex> Lock(m_Mutex);
		m_Shutdown = true;
		for(auto &Cv : m_aCvStart) Cv.notify_all();
	}
	for(std::thread &Thread : m_vThreads)
	{
		if(Thread.joinable())
			Thread.join();
	}
	m_vThreads.clear();
	m_vWorkerSims.clear();
	m_NumThreads = 1;
	m_Started = false;
	m_Shutdown = false;
}

void CNullParallel::WorkerLoop(int WorkerId)
{
	unsigned long long LastGen = 0;
	for(;;)
	{
		const std::function<void(int, int)> *pFn = nullptr;
		int NumItems = 0;
		bool Participate = false;
		{
			std::unique_lock<std::mutex> Lock(m_Mutex);
			m_aCvStart[WorkerId - 1].wait(Lock, [&] { return m_Shutdown || m_Generation != LastGen; });
			if(m_Shutdown)
				return;
			LastGen = m_Generation;
			pFn = m_pFn;
			NumItems = m_NumItems;
			// Only participants may touch the pending count. An inactive worker
			// may still observe a newer generation after a spurious wakeup.
			Participate = WorkerId < m_ActiveWorkers;
			if(Participate && m_Opportunistic)
				++m_Pending;
		}

		if(Participate && pFn != nullptr)
		{
			// Pull the next item until they run out. One atomic step per rollout is
			// nothing beside the rollout, and it means a worker that draws a cheap
			// (early-death) rollout immediately grabs another rather than idling.
			for(int Index = m_NextItem.fetch_add(1, std::memory_order_relaxed); Index < NumItems;
				Index = m_NextItem.fetch_add(1, std::memory_order_relaxed))
			{
				(*pFn)(WorkerId, Index);
			}

			std::unique_lock<std::mutex> Lock(m_Mutex);
			if(--m_Pending == 0)
				m_CvDone.notify_one();
		}
	}
}

void CNullParallel::Run(int NumItems, int Workers, const std::function<void(int Worker, int Index)> &fn, bool Opportunistic)
{
	if(NumItems <= 0)
		return;

	Workers = std::clamp(Workers, 1, m_NumThreads);

	// No parallelism asked for (or available): run it all inline on the caller, so the
	// path is identical to the sequential one.
	if(Workers <= 1)
	{
		for(int Index = 0; Index < NumItems; Index++)
			fn(0, Index);
		return;
	}

	{
		std::unique_lock<std::mutex> Lock(m_Mutex);
		m_pFn = &fn;
		m_NumItems = NumItems;
		m_ActiveWorkers = Workers;
		m_NextItem.store(0, std::memory_order_relaxed);
		m_Opportunistic = Opportunistic;
		m_Pending = Opportunistic ? 0 : Workers - 1;
		m_Generation++;
		// Wake exactly this run's participants. A narrow search must not wake
		// every other core only to contend on the mutex and go straight to sleep.
		for(int Worker = 1; Worker < Workers; ++Worker)
			m_aCvStart[Worker - 1].notify_one();
	}

	// The calling (main) thread is worker 0 and pulls items alongside the workers.
	for(int Index = m_NextItem.fetch_add(1, std::memory_order_relaxed); Index < NumItems;
		Index = m_NextItem.fetch_add(1, std::memory_order_relaxed))
	{
		fn(0, Index);
	}

	{
		std::unique_lock<std::mutex> Lock(m_Mutex);
		// All items have been claimed. Close admission under the same lock
		// used to register workers, then join all owners of stack references.
		if(Opportunistic)
			m_ActiveWorkers = 0;
		m_CvDone.wait(Lock, [&] { return m_Pending == 0; });
		m_pFn = nullptr;
	}
}
