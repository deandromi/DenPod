// DenPod companion — the calm, flat museum canvas behind First Install.
//
// §5.4's backdrop is the plain canvas. No timeline-driven glow, no gradients,
// no drifting motes: the room illustrations and type carry the moment.

import SwiftUI

struct FirstInstallSplashBackground: View {
    let stage: FirstInstallStage
    let accent: DenPodAccent

    var body: some View {
        DenPodTheme.canvas
            .ignoresSafeArea()
            .allowsHitTesting(false)
            .accessibilityHidden(true)
    }
}
