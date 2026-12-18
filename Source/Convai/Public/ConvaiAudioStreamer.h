// Copyright 2022 Convai Inc. All Rights Reserved.

#pragma once
//#include "CoreMinimal.h"
// #undef UpdateResource
#include "Components/AudioComponent.h"
#include "ConvaiDefinitions.h"
#include "ConvaiThreadSafeBuffers.h"
#include "ConvaiTalkingPower.h"
#include "Misc/ScopeLock.h"
#include "Interfaces/VoiceCodec.h"

#include "CoreTypes.h"
#include "Templates/UnrealTemplate.h"
#include "HAL/PlatformAtomics.h"
#include "HAL/PlatformMisc.h"
#include <atomic>

#include "ConvaiAudioStreamer.generated.h"

#define NUM_ENTROPY_VALUES 5

DECLARE_LOG_CATEGORY_EXTERN(ConvaiAudioStreamerLog, Log, All);

class USoundWaveProcedural;
class IConvaiLipSyncInterface;
class IConvaiLipSyncExtendedInterface;
class IConvaiVisionInterface;


/**
 * Template for queues.
 *
 * This template implements an unbounded non-intrusive queue using a lock-free linked
 * list that stores copies of the queued items. The template can operate in two modes:
 * Multiple-producers single-consumer (MPSC) and Single-producer single-consumer (SPSC).
 *
 * The queue is thread-safe in both modes. The Dequeue() method ensures thread-safety by
 * writing it in a way that does not depend on possible instruction reordering on the CPU.
 * The Enqueue() method uses an atomic compare-and-swap in multiple-producers scenarios.
 *
 * @param T The type of items stored in the queue.
 * @param Mode The queue mode (single-producer, single-consumer by default).
 * @todo gmp: Implement node pooling.
 */
template<typename T, EQueueMode Mode = EQueueMode::Spsc>
class TConvaiQueue
{
public:
	using FElementType = T;

	/** Default constructor. */
	TConvaiQueue()
	{
		Head = Tail = new TNode();
	}

	/** Destructor. */
	~TConvaiQueue()
	{
		while (Tail != nullptr)
		{
			TNode* Node = Tail;
			Tail = Tail->NextNode;

			delete Node;
		}
	}

	/**
	 * Removes and returns the item from the tail of the queue.
	 *
	 * @param OutValue Will hold the returned value.
	 * @return true if a value was returned, false if the queue was empty.
	 * @note To be called only from consumer thread.
	 * @see Empty, Enqueue, IsEmpty, Peek, Pop
	 */
	bool Dequeue(FElementType& OutItem)
	{
		TNode* Popped = Tail->NextNode;

		if (Popped == nullptr)
		{
			return false;
		}

		TSAN_AFTER(&Tail->NextNode);
		OutItem = MoveTemp(Popped->Item);

		TNode* OldTail = Tail;
		Tail = Popped;
		Tail->Item = FElementType();
		delete OldTail;

		return true;
	}

	/**
	 * Empty the queue, discarding all items.
	 *
	 * @note To be called only from consumer thread.
	 * @see Dequeue, IsEmpty, Peek, Pop
	 */
	void Empty()
	{
		while (Pop());
	}

	/**
	 * Adds an item to the head of the queue.
	 *
	 * @param Item The item to add.
	 * @return true if the item was added, false otherwise.
	 * @note To be called only from producer thread(s).
	 * @see Dequeue, Pop
	 */
	bool Enqueue(const FElementType& Item)
	{
		TNode* NewNode = new TNode(Item);

		if (NewNode == nullptr)
		{
			return false;
		}

		TNode* OldHead;

		if (Mode == EQueueMode::Mpsc)
		{
			OldHead = (TNode*)FPlatformAtomics::InterlockedExchangePtr((void**)&Head, NewNode);
			TSAN_BEFORE(&OldHead->NextNode);
			FPlatformAtomics::InterlockedExchangePtr((void**)&OldHead->NextNode, NewNode);
		}
		else
		{
			OldHead = Head;
			Head = NewNode;
			TSAN_BEFORE(&OldHead->NextNode);
			FPlatformMisc::MemoryBarrier();
			OldHead->NextNode = NewNode;
		}

		return true;
	}

	/**
	 * Adds an item to the head of the queue.
	 *
	 * @param Item The item to add.
	 * @return true if the item was added, false otherwise.
	 * @note To be called only from producer thread(s).
	 * @see Dequeue, Pop
	 */
	bool Enqueue(FElementType&& Item)
	{
		TNode* NewNode = new TNode(MoveTemp(Item));

		if (NewNode == nullptr)
		{
			return false;
		}

		TNode* OldHead;

		if (Mode == EQueueMode::Mpsc)
		{
			OldHead = (TNode*)FPlatformAtomics::InterlockedExchangePtr((void**)&Head, NewNode);
			TSAN_BEFORE(&OldHead->NextNode);
			FPlatformAtomics::InterlockedExchangePtr((void**)&OldHead->NextNode, NewNode);
		}
		else
		{
			OldHead = Head;
			Head = NewNode;
			TSAN_BEFORE(&OldHead->NextNode);
			FPlatformMisc::MemoryBarrier();
			OldHead->NextNode = NewNode;
		}

		return true;
	}

	/**
	 * Checks whether the queue is empty.
	 *
	 * @return true if the queue is empty, false otherwise.
	 * @note To be called only from consumer thread.
	 * @see Dequeue, Empty, Peek, Pop
	 */
	bool IsEmpty() const
	{
		return (Tail->NextNode == nullptr);
	}

	/**
	 * Peeks at the queue's tail item without removing it.
	 *
	 * @param OutItem Will hold the peeked at item.
	 * @return true if an item was returned, false if the queue was empty.
	 * @note To be called only from consumer thread.
	 * @see Dequeue, Empty, IsEmpty, Pop
	 */
	bool Peek(FElementType& OutItem) const
	{
		if (Tail->NextNode == nullptr)
		{
			return false;
		}

		OutItem = Tail->NextNode->Item;

		return true;
	}

	/**
	 * Peek at the queue's tail item without removing it.
	 *
	 * This version of Peek allows peeking at a queue of items that do not allow
	 * copying, such as TUniquePtr.
	 *
	 * @return Pointer to the item, or nullptr if queue is empty
	 */
	FElementType* Peek()
	{
		if (Tail->NextNode == nullptr)
		{
			return nullptr;
		}

		return &Tail->NextNode->Item;
	}

	/**
	 * Peek at the queue's head item
	 *
	 *
	 * @return Pointer to the item, or nullptr if queue is empty
	 */
	FElementType* PeekHead()
	{
		if (Tail->NextNode == nullptr)
		{
			return nullptr;
		}

		return &Head->Item;
	}


	FORCEINLINE const FElementType* Peek() const
	{
		return const_cast<TConvaiQueue*>(this)->Peek();
	}

	/**
	 * Removes the item from the tail of the queue.
	 *
	 * @return true if a value was removed, false if the queue was empty.
	 * @note To be called only from consumer thread.
	 * @see Dequeue, Empty, Enqueue, IsEmpty, Peek
	 */
	bool Pop()
	{
		TNode* Popped = Tail->NextNode;

		if (Popped == nullptr)
		{
			return false;
		}

		TSAN_AFTER(&Tail->NextNode);

		TNode* OldTail = Tail;
		Tail = Popped;
		Tail->Item = FElementType();
		delete OldTail;

		return true;
	}

private:

	/** Structure for the internal linked list. */
	struct TNode
	{
		/** Holds a pointer to the next node in the list. */
		TNode* volatile NextNode;

		/** Holds the node's item. */
		FElementType Item;

		/** Default constructor. */
		TNode()
			: NextNode(nullptr)
		{ }

		/** Creates and initializes a new node. */
		explicit TNode(const FElementType& InItem)
			: NextNode(nullptr)
			, Item(InItem)
		{ }

		/** Creates and initializes a new node. */
		explicit TNode(FElementType&& InItem)
			: NextNode(nullptr)
			, Item(MoveTemp(InItem))
		{ }
	};

	/** Holds a pointer to the head of the list. */
	MS_ALIGN(16) TNode* volatile Head GCC_ALIGN(16);

	/** Holds a pointer to the tail of the list. */
	TNode* Tail;

private:

	/** Hidden copy constructor. */
	TConvaiQueue(const TConvaiQueue&) = delete;

	/** Hidden assignment operator. */
	TConvaiQueue& operator=(const TConvaiQueue&) = delete;
};

UCLASS()
class CONVAI_API UConvaiAudioStreamer : public UAudioComponent
{
	GENERATED_UCLASS_BODY()

	DECLARE_DYNAMIC_MULTICAST_SPARSE_DELEGATE(FOnStartedTalkingSignature, UConvaiAudioStreamer, OnStartedTalkingDelegate);
	DECLARE_DYNAMIC_MULTICAST_SPARSE_DELEGATE(FOnFinishedTalkingSignature, UConvaiAudioStreamer, OnFinishedTalkingDelegate);
	DECLARE_DYNAMIC_MULTICAST_SPARSE_DELEGATE(FOnFacialDataReadySignature, UConvaiAudioStreamer, OnFacialDataReadyDelegate);

public:
	void PlayVoiceData(uint8* VoiceData, uint32 VoiceDataSize, bool ContainsHeaderData=true, uint32 SampleRate=21000, uint32 NumChannels=1);

	void PlayVoiceData(uint8* VoiceData, uint32 VoiceDataSize, bool ContainsHeaderData, FAnimationSequence FaceSequence, uint32 SampleRate = 21000, uint32 NumChannels = 1);

	void ForcePlayVoice(USoundWave* VoiceToPlay);

	void StopVoice();

	void PauseVoice();

	void ResumeVoice();

	void StopVoiceWithFade(float InRemainingVoiceFadeOutTime);

	void ResetVoiceFade();

	void UpdateVoiceFade(float DeltaTime);

	bool IsVoiceCurrentlyFading() const;

	bool IsLocal() const;

	//~ Audio Recording Functions
	/** Start recording incoming audio data */
	void StartRecordingIncomingAudio();

	/** Stop recording and return the recorded audio as a SoundWave */
	USoundWave* FinishRecordingIncomingAudio();

	/** Check if currently recording incoming audio */
	bool IsRecordingIncomingAudio() const { return bIsRecordingIncomingAudio; }

	/** Called when starts to talk */
	UPROPERTY(BlueprintAssignable, Category = "Convai")
	FOnStartedTalkingSignature OnStartedTalkingDelegate;

	/** Called when stops to talk */
	UPROPERTY(BlueprintAssignable, Category = "Convai")
	FOnFinishedTalkingSignature OnFinishedTalkingDelegate;

	/** Called when there are LipSync facial data available */
	UPROPERTY(BlueprintAssignable, Category = "Convai|LipSync")
	FOnFacialDataReadySignature OnFacialDataReadyDelegate;

	IConvaiLipSyncInterface* FindFirstLipSyncComponent();

	UFUNCTION(BlueprintCallable, Category = "Convai|LipSync")
	bool SetLipSyncComponent(UActorComponent* LipSyncComponent);

	/** Returns true, if an LipSync Component was available and attached to the character */
	UFUNCTION(BlueprintPure, BlueprintCallable, Category = "Convai|LipSync")
	bool SupportsLipSync();

	IConvaiVisionInterface* FindFirstVisionComponent();

	UFUNCTION(BlueprintCallable, Category = "Convai|Vision")
	bool SetVisionComponent(UActorComponent* VisionComponent);

	/** Returns true, if an Vision Component was available and attached to the character */
	UFUNCTION(BlueprintPure, BlueprintCallable, Category = "Convai|Vision")
	bool SupportsVision();

public:
	// UActorComponent interface
	virtual void BeginPlay() override;
	virtual void TickComponent(float DeltaTime, enum ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	// UObject Interface.
	virtual void BeginDestroy() override;

public:

	FTimerHandle LypSyncTimeoutTimerHandle;
	bool IsTalking = false;
	float TotalVoiceFadeOutTime;
	float RemainingVoiceFadeOutTime;

	UPROPERTY()
	USoundWaveProcedural* SoundWaveProcedural;

	/** Set on the game thread. A provider that is no UObject, assigned here from C++, is still read by animation
	 *  workers until the next tick after it is cleared, so it must outlive that tick. */
	IConvaiLipSyncInterface* ConvaiLipSync;
	IConvaiVisionInterface* ConvaiVision;

	void PlayLipSyncWithPrecomputedFacialAnimationSynced(FAnimationSequence& FaceSequence);

	void PlayLipSyncWithPrecomputedFacialAnimation(FAnimationSequence FaceSequence);

	void PlayLipSync(uint8* InPCMData, uint32 InPCMDataSize, uint32 InSampleRate, uint32 InNumChannels);

	void StopLipSync();

	void PauseLipSync() const;

	void ResumeLipSync() const;

	// Called when no more audio is expected - logs stats and notifies lipsync
	void MarkEndOfAudio();

	virtual bool CanUseLipSync();

	virtual void ForceRecalculateLipsyncStartTime();

	virtual bool CanUseVision();

	void OnFacialDataReadyCallback();

	static void OnLipSyncTimeOut();


	UFUNCTION(BlueprintPure, Category = "Convai|LipSync", Meta = (Tooltip = "Returns last predicted facial data scores"))
	TArray<float> GetFacialData() const;

	UFUNCTION(BlueprintPure, Category = "Convai|LipSync", Meta = (Tooltip = "Returns list of facial data names"))
	TArray<FString> GetFacialDataNames() const;

	UFUNCTION(BlueprintPure, Category = "Convai|LipSync", Meta = (Tooltip = "Returns map of blendshapes"))
	TMap<FName, float> ConvaiGetFaceBlendshapes() const;

	UFUNCTION(BlueprintPure, Category = "Convai|LipSync", Meta = (Tooltip = "Returns true if the underlying lipsync system has frames it can currently produce"))
	bool HasPlayableFaceFrames() const;

	UFUNCTION(BlueprintPure, Category = "Convai|LipSync", Meta = (Tooltip = "Returns the current lip sync mode (VisemeBased, BS_MHA, BS_ArKIT)"))
	virtual EC_LipSyncMode GetLipSyncMode();

	UFUNCTION(BlueprintPure, Category = "Convai|LipSync", Meta = (Tooltip = "True if the output facial data is in Blendshape format"))
	bool GeneratesFacialDataAsBlendshapes();

	virtual void onAudioStarted();
	virtual void onAudioFinished();

// Track if audio is currently playing
bool bIsPlayingAudio;

// Configuration parameters
float MinBufferDuration;

// Thread-safe buffers for transport thread -> game thread communication
FAudioRingBuffer AudioRingBuffer;      // For incoming audio from transport thread
FAudioRingBuffer LipSyncAudioRingBuffer; // For lipsync audio (only used when lipsync doesn't use precomputed data)
FLipSyncBuffer LipSyncBuffer;          // For accumulating lipsync frames

// Track total audio received from WebRTC for debugging
uint32 TotalAudioBytesReceived;
uint32 LastReceivedSampleRate;
uint32 LastReceivedNumChannels;

// Track audio statistics
uint32 TotalAudioFramesReceived;

// Track total bytes queued to SoundWaveProcedural for playback time calculation
uint64 TotalBytesQueuedToAudio;
uint32 AudioPlaybackSampleRate;
uint32 AudioPlaybackNumChannels;

// Wall-clock time (FPlatformTime::Seconds()) when the current talking session started.
// Used as an upper bound for playback time estimation.
double AudioPlaybackStartTime;

/**
 * Returns the current audio playback time in seconds.
 * Uses byte-consumption tracking (TotalBytesQueued - AvailableBytes) and wall-clock
 * time since playback started, returning whichever is lower.
 * @return Playback time in seconds since audio started
 */
UFUNCTION(BlueprintPure, Category = "Convai|Audio")
double GetAudioPlaybackTime() const;

/**
 * Smoothed audio activity from 0 (silent) to 1, normalized to the recent voice level.
 * Use for cosmetic animation blends, or compare against e.g. 0.1 for a talking animation.
 * Pauses between words can lower this value. It does not indicate that the bot turn ended
 * and must not replace GetIsTalking for conversation, action, or interruption logic.
 */
UFUNCTION(BlueprintPure, Category = "Convai|Audio")
float GetTalkingPower() const;

// Audio handling functions (called from transport thread - lightweight)
void HandleAudioReceived(uint8* AudioData, uint32 AudioDataSize, bool ContainsHeaderData, uint32 SampleRate, uint32 NumChannels);
void HandleLipSyncReceived(FAnimationSequence& FaceSequence);

// Processing functions (called from game thread - heavy logic)
void ProcessIncomingAudio(bool Force = false);
void ProcessIncomingPrecomputedLipSync();  // Process precomputed facial animation data from server
void ProcessIncomingNonPrecomputedLipSync();  // Process audio for real-time lipsync inference
void ForcePlayBufferedAudio();

// Helper function to dequeue audio data if ready, returns number of bytes dequeued (0 if not ready)
uint32 TryDequeueAudioChunk(TArray<uint8>& OutAudioData, uint32& OutSampleRate, uint32& OutNumChannels, bool Force = false);

/**
 * Returns the duration of content (audio) that is
 * currently playing or buffered and ready to play.
 * @return Duration in seconds of content remaining
 */
UFUNCTION(BlueprintPure, Category = "Convai|Audio")
double GetRemainingContentDuration() const;


private:

	FConvaiTalkingPower TalkingPower;
	mutable FCriticalSection TalkingPowerLock;
	double TalkingPowerLastPlaybackTime = 0.0;
	float TalkingPowerStallTime = 0.0f;
	void UpdateTalkingPower(float DeltaTime);

	// Reusable buffer for processing audio chunks (avoids repeated allocations)
	TArray<uint8> AudioChunkBuffer;

	// Reusable buffer for lipsync audio processing (avoids repeated allocations)
	TArray<uint8> LipSyncAudioChunkBuffer;

	// Per-tick dequeue cap in seconds. Small enough that a post-hitch backlog
	// dump cannot spike TotalBytesQueuedToAudio by more than this duration per
	// tick — which keeps BytesConsumed bounded under a bursty sink (e.g. Pixel
	// Streaming's WebRTC encoder). Large enough to bridge normal tick spacing
	// without underrunning SoundWaveProcedural.
	static constexpr float MaxChunkDurationSec = 0.15f; // 150 ms

	// Monotonic-clamp state for GetAudioPlaybackTime(): prevents backward jumps
	// and forward overshoot faster than wall-clock. Needed because bursty audio
	// sinks (e.g. Pixel Streaming's WebRTC encoder draining the SoundWaveProcedural
	// in a catch-up burst after a hitch) can otherwise jump the reported time
	// by hundreds of ms and cause the FaceSync frame selector to skip ahead.
	mutable double LastReportedPlaybackTime = 0.0;
	mutable double LastReportedWallClock = 0.0;
	mutable FCriticalSection PlaybackTimeLock;

	// The face's clock, under PlaybackTimeLock: the playback clock less LipSyncClockLag, or
	// LipSyncClockShownAt while it waits over silence the face has no frames for.
	static constexpr uint8 LipSyncFollowing = 0;
	/** Out of frames: the voice that follows tells a gap from frames that are late. */
	static constexpr uint8 LipSyncStarved = 1;
	static constexpr uint8 LipSyncHeld = 2;
	static constexpr uint8 LipSyncFramesLate = 3;
	uint8 LipSyncClockState = LipSyncFollowing;
	double LipSyncClockLag = 0.0;
	/** The face clock when the voice returns, and what it shows until then, including over a stopped reply's last
	 *  syllables: where the next frames begin. */
	double LipSyncClockHeldAt = 0.0;
	double LipSyncClockShownAt = 0.0;
	/** What the face last showed while it waited: once the voice returns, it does not go back before it. */
	double LipSyncClockFloor = 0.0;
	double LipSyncLastPlayhead = 0.0;
	/** While starved: the voice and unbroken quiet played since, and the voice that still means a gap. */
	double LipSyncStarvedVoice = 0.0;
	double LipSyncStarvedQuiet = 0.0;
	double LipSyncStarvedVoiceAllowed = 0.0;
	/** Starved over what may be a stopped reply's last syllables: frames that arrive are for the voice to come. */
	bool bLipSyncStarvedAfterCut = false;
	/** While the face follows the voice for late frames: the last verdict, from an analysed window at the playhead or
	 *  the pulls since a tick. */
	bool bLipSyncLateQuiet = false;
	/** Voice played as a stopped reply's last syllables since the stop, over every wait for them. */
	double LipSyncStaleVoicePlayed = 0.0;
	/** Game thread: frames reached the face since the streamer last stopped it. */
	bool bLipSyncFramesSinceStop = false;
	/** Game thread: where the frames the streamer has handed the face since it last stopped it end, on the face's
	 *  timeline. */
	double LipSyncFramesEnd = 0.0;
	/** Game thread: frames reached the face since the face's clock last looked. */
	bool bLipSyncFramesArrived = false;
	/** Game thread: FPlatformTime::Seconds() of the last stop made while the voice played (talking, or a reply
	 *  being pulled or pushed), until frames reach the face or the stopped reply's last syllables play out; 0 when
	 *  none. */
	double LipSyncVoiceCutSeconds = 0.0;
	/** Any thread: a stop found the voice playing before it flushed it. */
	std::atomic<bool> bLipSyncVoiceCutPending{false};
	/** Render thread, one per pull of the ring: pulls whose level was at or below the talking-power noise floor, and
	 *  the rest; a pull under 5 ms counts as neither. Without a start cushion the render thread plays most voice before
	 *  a tick can analyse it in the ring. */
	std::atomic<uint32> QuietPulls{0};
	std::atomic<uint32> VoicedPulls{0};
	/** Game thread: the counts the face's clock last saw. */
	uint32 LipSyncSeenQuietPulls = 0;
	uint32 LipSyncSeenVoicedPulls = 0;
	friend class UConvaiStreamingVoiceWave;
	/** Render thread: counts one pull of the ring, Bytes of interleaved 16-bit PCM. */
	void CountPulledVoice(const uint8* PCM, uint32 Bytes, uint32 SampleRate, uint32 Channels);

protected:
	// Set from the audio thread when the stutter grace window expires with data
	// still in the ring buffer below MinBufferDuration. The game thread tick
	// reads and clears this to pass Force=true to ProcessIncomingAudio, bypassing
	// the min-buffer guard so the remainder drains and onAudioFinished fires.
	TAtomic<bool> bForceFlushPending{false};

	/** Game thread only: drops a lip-sync or vision binding whose component has been destroyed,
	 *  adopts one assigned straight to ConvaiLipSync or ConvaiVision, and republishes the
	 *  lip-sync state the transport thread reads. */
	void RefreshBindings();

	/** HandleLipSyncReceived for a sequence the caller gives up: its frames are moved into
	 *  LipSyncBuffer instead of copied. Any thread. */
	void HandleLipSyncReceivedByMove(FAnimationSequence&& FaceSequence);

private:
	// The game thread is the only writer of ConvaiLipSync and ConvaiVision. Kept together so
	// ticket 36 can turn them into one capability snapshot.
	void BindLipSync(IConvaiLipSyncInterface* LipSync);
	void BindVision(IConvaiVisionInterface* Vision);
	void PublishLipSyncIngress();
	/** Any thread: the bound provider, or null once its component is destroyed or, on the game
	 *  thread, once ConvaiLipSync no longer names it. Never writes. */
	IConvaiLipSyncInterface* GetLiveLipSync() const;
	TWeakObjectPtr<UObject> LipSyncObject;
	TWeakObjectPtr<UObject> VisionObject;
	// A bound provider that is no UObject, which has no weak pointer to read through. Its caller
	// keeps it alive while it is bound.
	std::atomic<IConvaiLipSyncInterface*> PlainLipSync{nullptr};
	// The raw values the weak pointers belong to; anything else was assigned directly.
	IConvaiLipSyncInterface* BoundLipSync = nullptr;
	IConvaiVisionInterface* BoundVision = nullptr;
	// Published for the transport thread: a weak pointer alone is not safe there, since
	// garbage collection can run mid-call.
	std::atomic<bool> bLipSyncBound{false};
	std::atomic<bool> bLipSyncInfersFromAudio{false};
	// The tick's next lookup for a chatbot that has no lip sync yet.
	double NextLipSyncLookupSeconds = 0.0;
#if WITH_TESTS
	friend struct FConvaiLipSyncTestAccessor;
	std::atomic<int32> LipSyncLookupsForTests{0};
#endif

	/** Game thread: drops what a caller's plain wave has queued. StopVoice flushes a streaming wave
	 *  itself, on whichever thread it runs. */
	void FlushVoiceWave();
	void ResetPlaybackTimeTracking();
	/** The bound face's playback clock: GetAudioPlaybackTime without the silence it had no frames for. */
	double GetLipSyncPlaybackTime() const;
	/** Game thread, each tick: holds the face's clock over silence it has no frames for. */
	void UpdateLipSyncClock();

	// Render-thread pull (UConvaiStreamingVoiceWave). Kept together so ticket 33 can move it into
	// the voice playback module.
	/** Game thread: SetSound and Play the voice wave in this format. */
	void ConfigureVoiceWave(uint32 SampleRate, uint32 NumChannels);
	/** Game thread, each tick while the render thread pulls: format, force request, talking start
	 *  and TalkingPower, which must not run on the render thread. */
	void TickVoicePull(bool bForce, uint32 ForceGeneration);
	void AnalyzePulledVoice();
	/** Bytes the render thread pulled on the current playback timeline. */
	uint64 GetPulledVoiceBytes() const;
	/** The streaming wave's flush count, 0 for any other wave. */
	uint32 GetVoiceFlushGeneration() const;
	/** ProcessIncomingAudio with a force decided at ForceGeneration: a stop since cancels it. */
	void ProcessIncomingAudioSince(bool Force, uint32 ForceGeneration);
	/** Playback-timeline position up to which pulled audio has been analysed for TalkingPower. */
	uint64 AnalyzedVoiceBytes = 0;
	TArray<uint8> AnalysisBuffer;
	/** GetPulledVoiceBytes() at the previous tick: talking starts only while audio is consumed. */
	uint64 PulledAtLastTick = 0;
	/** The wave's flush generation PulledAtLastTick was counted in. */
	uint32 PulledGenerationAtLastTick = 0;

	// What a stop, lip-sync stop or end of audio called off the game thread leaves for the next
	// tick, which applies it before it fades or plays anything.
	static constexpr uint8 PendingVoiceStop = 1 << 0;
	static constexpr uint8 PendingLipSyncStop = 1 << 1;
	static constexpr uint8 PendingEndOfAudio = 1 << 2;
	std::atomic<uint8> PendingGameThreadWork{0};
	// A lip-sync pause or resume called off the game thread: the later one wins, and a stop
	// applied in the same tick has the last word.
	static constexpr uint8 PendingLipSyncPause = 1;
	static constexpr uint8 PendingLipSyncResume = 2;
	mutable std::atomic<uint8> PendingLipSyncPlayback{0};
	void ApplyPendingGameThreadWork();
	/** StopVoice's game-thread half: everything except the locked rings. */
	void StopVoiceMedia();

#if ConvaiDebugMode
	struct FConvaiTimingStat
	{
		double Min = TNumericLimits<double>::Max();
		double Max = 0.0;
		double Total = 0.0;
	};

	struct FConvaiAudioStreamerStats
	{
		int32 SampleCount = 0;
		FConvaiTimingStat Tick;
		FConvaiTimingStat Fade;
		FConvaiTimingStat ProcessAudio;
		FConvaiTimingStat LipSync;
		FConvaiTimingStat FinishCheck;

		void Reset()
		{
			SampleCount = 0;
			Tick = {};
			Fade = {};
			ProcessAudio = {};
			LipSync = {};
			FinishCheck = {};
		}
	};

	FConvaiAudioStreamerStats AudioStreamerStats;
#endif

protected:
	//~ Audio Recording State
	TArray<uint8> IncomingAudioRecordBuffer;
	uint32 IncomingAudioRecordSampleRate;
	uint32 IncomingAudioRecordNumChannels;
	bool bIsRecordingIncomingAudio;
	FCriticalSection IncomingAudioRecordLock;

	/** Called internally when audio is received - subclasses can override to add recording */
	virtual void OnAudioReceivedForRecording(uint8* AudioData, uint32 AudioDataSize, uint32 SampleRate, uint32 NumChannels);
};
