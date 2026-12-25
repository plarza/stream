import CoreImage
import CoreImage.CIFilterBuiltins
import SwiftUI

/// The cover, blurred to stand behind the player: made once when the song starts and drawn as a picture. Blurring it live
/// cost a whole screen's blur in every frame the player opened, closed or was pulled.
enum Backdrop {
    private static var made: [String: CGImage] = [:]

    static func ready(_ art: String?) -> CGImage? { art.flatMap { made[$0] } }

    @discardableResult static func make(_ art: String?) async -> CGImage? {
        guard let art, !art.isEmpty else { return nil }
        if let hit = made[art] { return hit }
        guard let cover = await Cover.picture(art, pixels: 128)?.image, let blurred = await blur(cover) else { return nil }
        if made.count >= 32 { made = [:] }
        made[art] = blurred
        return blurred
    }

    nonisolated private static let context = CIContext(options: [.cacheIntermediates: false])

    @concurrent nonisolated private static func blur(_ cover: CGImage) async -> CGImage? {
        let from = CIImage(cgImage: cover), soft = CIFilter.gaussianBlur(), rich = CIFilter.colorControls()
        (soft.inputImage, soft.radius) = (from.clampedToExtent(), Float(cover.width) * 0.08)
        (rich.inputImage, rich.saturation) = (soft.outputImage, 1.5)
        return rich.outputImage.flatMap { context.createCGImage($0.cropped(to: from.extent), from: from.extent) }
    }
}
