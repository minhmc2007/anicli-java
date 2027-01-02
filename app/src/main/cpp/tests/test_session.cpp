#include "anicli/fg/engine.h"
#include "test_suites.h"

namespace anicli::fg::tests {

int runSessionTests() {
    const int start_failures = failuresRef();

    // Valid lifecycle transitions.
    CHECK_TRUE(isAllowedPlaybackTransition(PlaybackState::Idle, PlaybackState::Initializing));
    CHECK_TRUE(isAllowedPlaybackTransition(PlaybackState::Initializing,
                                           PlaybackState::WaitingForFrames));
    CHECK_TRUE(isAllowedPlaybackTransition(PlaybackState::WaitingForFrames,
                                           PlaybackState::Streaming));
    CHECK_TRUE(isAllowedPlaybackTransition(PlaybackState::Streaming, PlaybackState::Paused));
    CHECK_TRUE(isAllowedPlaybackTransition(PlaybackState::Paused, PlaybackState::Streaming));
    CHECK_TRUE(isAllowedPlaybackTransition(PlaybackState::Streaming, PlaybackState::Bypassed));
    CHECK_TRUE(isAllowedPlaybackTransition(PlaybackState::Streaming, PlaybackState::Failed));
    CHECK_TRUE(isAllowedPlaybackTransition(PlaybackState::Failed, PlaybackState::Released));
    CHECK_TRUE(isAllowedPlaybackTransition(PlaybackState::Released, PlaybackState::Idle));

    // Invalid transitions.
    CHECK_TRUE(!isAllowedPlaybackTransition(PlaybackState::Idle, PlaybackState::Streaming));
    CHECK_TRUE(!isAllowedPlaybackTransition(PlaybackState::Bypassed, PlaybackState::Streaming));
    CHECK_TRUE(!isAllowedPlaybackTransition(PlaybackState::Failed, PlaybackState::Paused));
    CHECK_TRUE(!isAllowedPlaybackTransition(PlaybackState::Released,
                                            PlaybackState::Streaming));

    // Geometry/config reset clears session timeline state.
    {
        VideoGeometry geometry{};
        geometry.coded_width = 1920;
        geometry.coded_height = 1080;
        geometry.visible_width = 1920;
        geometry.visible_height = 1080;
        geometry.surface_width = 2400;
        geometry.surface_height = 1080;
        geometry.visible_rect = {0, 0, 1920, 1080};
        geometry.pixel_aspect_ratio = {1, 1};
        InterpolationConfig config = InterpolationConfig::defaults();
        config.target_fps = 120;

        PlaybackSession session{};
        session.state = PlaybackState::Streaming;
        session.source_fps_estimate = 24.0f;
        session.last_presentation_ns = 12345;
        session.pair.is_cut = true;
        session.motion.valid = true;
        resetPlaybackSession(session, geometry, config);
        CHECK_TRUE(session.geometry.coded_width == 1920);
        CHECK_TRUE(session.geometry.coded_height == 1080);
        CHECK_TRUE(session.config.target_fps == 120);
        CHECK_TRUE(!session.pair.is_cut);
        CHECK_TRUE(!session.motion.valid);
        CHECK_NEAR(session.source_fps_estimate, 0.0, 1e-6);
        CHECK_TRUE(session.last_presentation_ns == 0);
    }

    // Timeline reset keeps geometry/config intact.
    {
        VideoGeometry geometry{};
        geometry.coded_width = 1280;
        geometry.coded_height = 720;
        geometry.visible_width = 1280;
        geometry.visible_height = 720;
        geometry.surface_width = 1280;
        geometry.surface_height = 720;
        InterpolationConfig config = InterpolationConfig::defaults();
        config.target_fps = 60;
        PlaybackSession session{};
        session.state = PlaybackState::Streaming;
        resetPlaybackSession(session, geometry, config);
        session.pair.is_static = true;
        session.motion.valid = true;
        session.source_fps_estimate = 23.976f;
        resetPlaybackSessionTimeline(session);
        CHECK_TRUE(session.geometry.coded_width == 1280);
        CHECK_TRUE(session.config.target_fps == 60);
        CHECK_TRUE(session.state == PlaybackState::Streaming);
        CHECK_TRUE(!session.pair.is_static);
        CHECK_TRUE(!session.motion.valid);
        CHECK_NEAR(session.source_fps_estimate, 0.0, 1e-6);
    }

    // Config defaults.
    {
        InterpolationConfig config = InterpolationConfig::defaults();
        CHECK_TRUE(config.max_lookahead_frames == 1);
        CHECK_TRUE(config.enabled);
        CHECK_TRUE(config.target_fps == 60 || config.target_fps == 120);
        CHECK_TRUE(config.source_fps_tolerance.min_fps <= 23.976f);
        CHECK_TRUE(config.source_fps_tolerance.max_fps >= 24.0f);
    }

    return failuresRef() - start_failures;
}

}  // namespace anicli::fg::tests
