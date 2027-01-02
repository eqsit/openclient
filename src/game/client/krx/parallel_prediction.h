#ifndef GAME_CLIENT_KRX_PARALLEL_PREDICTION_H
#define GAME_CLIENT_KRX_PARALLEL_PREDICTION_H

#include "worker_pool.h"

#include <game/client/prediction/gameworld.h>
#include <game/collision.h>

#include <algorithm>
#include <functional>
#include <future>
#include <vector>

namespace OpenKrx
{
	// Use the client's shared KRX queue, not the general engine pool.
	inline void RunPredictionRanges(IEngine *pEngine, int Count, const std::function<void(int, int)> &Range)
	{
		if(Count <= 0)
			return;
		static thread_local bool s_InPrediction = false;
		auto *pPool = dynamic_cast<CWorkerPool *>(pEngine);
		// The client joins synchronous searches before shutting down this
		// pool. Other adapters can silently reject jobs. Nested predictions
		// must not block waiting for the worker that is running them.
		if(s_InPrediction || !pPool || pPool->JobThreadCount() <= 0)
		{
			Range(0, Count);
			return;
		}
		const int Workers = std::min(Count, pPool->JobThreadCount());
		std::vector<std::future<void>> vResults;
		vResults.reserve(Workers);
		int Begin = 0;
		for(int I = 0; I < Workers; ++I)
		{
			const int End = Begin + Count / Workers + (I < Count % Workers);
			vResults.push_back(CWorkerTask::Submit(pPool, [Range, Begin, End] {
				s_InPrediction = true;
				Range(Begin, End);
				s_InPrediction = false;
			}));
			Begin = End;
		}
		for(auto &Result : vResults)
			Result.get();
	}

	inline void ParallelPrediction(const CGameWorld &Source, IEngine *pEngine, int Count, std::function<void(const CGameWorld &, int)> Evaluate)
	{
		RunPredictionRanges(pEngine, Count, [&Source, Evaluate](int Begin, int End) {
			auto pCollision = Source.Collision()->CreateSynchronousPredictionCopy();
			CGameWorld World;
			World.CopyWorldIsolated(&Source);
			World.RebindCollision(pCollision.get());
			for(int I = Begin; I < End; ++I)
				Evaluate(World, I);
		});
	}
}
#endif
