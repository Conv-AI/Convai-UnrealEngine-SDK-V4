"""Bounded, local game-viewport review. No desktop capture, input or network access."""

import time
from pathlib import Path
from uuid import uuid4

import unreal


_active = None
_EMOTIONS = ("JOY", "TRUST", "FEAR", "SURPRISE", "SADNESS", "DISGUST", "ANGER")


def _world():
    return unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_game_world()


def _state(bot):
    return dict(talking=bot.get_is_talking(), power=round(bot.get_talking_power(), 4),
                scores={name: round(bot.get_emotion_score(getattr(unreal.BasicEmotions, name)), 3)
                        for name in _EMOTIONS})


class _Review:
    def __init__(self, world, bot, count, wait):
        self.world = world
        self.bot = bot
        self.actor = bot.get_owner().get_path_name()
        self.controller = unreal.GameplayStatics.get_player_controller(world, 0)
        if not self.controller:
            raise RuntimeError("Start local Play with a player viewport.")
        _state(bot)  # Check bindings before registering a callback.
        saved = Path(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_saved_dir())).resolve()
        self.folder = (saved / "ConvaiPlayReview" / uuid4().hex).resolve()
        if not self.folder.is_relative_to(saved):
            raise RuntimeError("Capture path leaves the project Saved directory.")
        self.folder.mkdir(parents=True)
        self.count = count
        self.wait = wait
        self.frames = []
        self.error = ""
        self.start = self.due = time.monotonic()
        self.handle = unreal.register_slate_post_tick_callback(self.tick)

    def stop(self, error=""):
        unreal.unregister_slate_post_tick_callback(self.handle)
        self.error = error
        self.handle = self.bot = self.world = self.controller = None

    def tick(self, delta):
        try:
            if _world() != self.world or not unreal.SystemLibrary.is_valid(self.bot):
                self.stop("Play ended or the character changed.")
                return
            now = time.monotonic()
            if now - self.start > 30:
                self.stop("Timed out waiting for playback or viewport images.")
                return
            if now < self.due:
                return
            if self.frames and not Path(self.frames[-1]["image"]).is_file():
                if now - self.due > 3:
                    self.stop("Missing viewport capture. Check rendering and use an SDR Play viewport.")
                return
            if len(self.frames) == self.count:
                self.stop()
                return
            state = _state(self.bot)
            # Keep one baseline before waiting. Silent input must never pass a playback check.
            if self.wait and self.frames:
                if state["power"] <= 0:
                    return
                self.wait = False
            path = self.folder / f"frame{len(self.frames):02}.png"
            unreal.SystemLibrary.execute_console_command(
                self.world, f'Shot filename="{path.as_posix()}" -nosuffix', self.controller)
            self.frames.append(dict(seconds=round(now - self.start, 3), image=str(path), **state))
            self.due = now + 0.125
        except Exception as error:
            self.stop(str(error))

    def result(self):
        frames = [f for f in self.frames if Path(f["image"]).is_file()]
        powers = [f["power"] for f in frames]
        peak = powers.index(max(powers)) if powers else None
        return dict(busy=self.handle is not None, error=self.error, actor=self.actor,
                    captured=len(frames), requested=self.count, folder=str(self.folder),
                    peakFrame=peak, powerVaried=len(set(powers)) > 1, frames=frames)


def start(actor_path="", frame_count=16, wait_for_power=False):
    global _active
    if _active and _active.handle is not None:
        raise RuntimeError("A review is already running. Read it before starting another.")
    if type(frame_count) is not int or not 2 <= frame_count <= 32:
        raise ValueError("Choose 2 to 32 frames.")
    world = _world()
    if not world:
        raise RuntimeError("Start Play before recording.")
    bots = [bot for actor in unreal.GameplayStatics.get_all_actors_of_class(world, unreal.Actor)
            if not actor_path or actor.get_path_name() == actor_path
            for bot in actor.get_components_by_class(unreal.ConvaiChatbotComponent)]
    if len(bots) != 1:
        raise ValueError("Choose one Play actor with one chatbot. Candidates: " +
                         str([bot.get_owner().get_path_name() for bot in bots][:20]))
    _active = _Review(world, bots[0], frame_count, wait_for_power)
    return _active.result()


def read():
    if not _active:
        raise RuntimeError("Start a review first.")
    return _active.result()
