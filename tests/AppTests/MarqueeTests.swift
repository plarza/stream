import QuartzCore
import Testing
@testable import Stream

/// A name too long for its box scrolls. The app before drew it on a schedule that could answer the
/// same moment for ever, and spun: here the system runs it, and nothing is asked again.
@MainActor
struct MarqueeTests {
    @Test func everyWidthMovesForward() throws {
        for step in 0..<(1 << 14) {
            let text = 61 + CGFloat(step) * 0.0625 + CGFloat(step % 7) * 0.013
            for box in [60, 119.5, 260, 393] as [CGFloat] {
                guard let lap = Lap(text: text, box: box) else {
                    #expect(text <= box + 1, "\(text) in \(box) should move")
                    continue
                }
                let a = lap.animation
                let times = try #require(a.keyTimes).map(\.doubleValue), places = try #require(a.values as? [CGFloat])
                #expect(times.first == 0 && times.last == 1)
                #expect(zip(times, times.dropFirst()).allSatisfy(<), "time stands still at \(text) in \(box)")
                // It rests, then goes exactly one length and gap to the left, never back.
                #expect(places == [0, 0, -(text + Lap.gap)])
                #expect(a.duration.isFinite && a.duration > Lap.rest)
                #expect(abs(times[1] * a.duration - Lap.rest) < 0.001)
                #expect(abs(Double(lap.distance) / (a.duration - Lap.rest) - Double(Lap.speed)) < 0.001)
            }
        }
    }

    @Test func whatFitsStaysStill() {
        #expect(Lap(text: 100, box: 100) == nil)
        #expect(Lap(text: 100.9, box: 100) == nil)
        #expect(Lap(text: 100, box: 0) == nil)
        #expect(Lap(text: .infinity, box: 100) == nil)
        #expect(Lap(text: .nan, box: 100) == nil)
    }
}
