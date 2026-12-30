// SPDX-License-Identifier: GPL-3.0-only
import AVFoundation
import CoreVideo
import Foundation

func time(_ value: CMTime) -> String {
    "\(value.value)/\(value.timescale) flags=\(value.flags.rawValue)"
}

func text(_ error: Error) -> String {
    let native = error as NSError
    return "\(native.domain) \(native.code): \(native.localizedDescription)"
}

func read(_ asset: AVAsset, _ track: AVAssetTrack) throws -> [String: Any] {
    let reader = try AVAssetReader(asset: asset)
    let settings: [String: Any] = track.mediaType == .video
        ? [kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA]
        : [AVFormatIDKey: kAudioFormatLinearPCM, AVLinearPCMBitDepthKey: 32,
           AVLinearPCMIsFloatKey: true, AVLinearPCMIsBigEndianKey: false,
           AVLinearPCMIsNonInterleaved: false]
    let output = AVAssetReaderTrackOutput(track: track, outputSettings: settings)
    output.alwaysCopiesSampleData = false
    guard reader.canAdd(output) else { return ["error": "Reader refused the decoded track"] }
    reader.add(output)
    if reader.startReading() {
        var samples = 0
        while let count = autoreleasepool(invoking: {
            output.copyNextSampleBuffer().map { CMSampleBufferGetNumSamples($0) }
        }) {
            samples += count
        }
        if reader.status == .completed && samples > 0 { return ["samples": samples] }
    }
    return ["error": reader.error.map(text) ?? "Reader completed without decoded samples"]
}

func export(_ asset: AVURLAsset) async -> [String: Any] {
    let url = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString + ".mov")
    // Temporary export cleanup is best-effort and cannot change the probe result.
    defer { try? FileManager.default.removeItem(at: url) }
    guard let session = AVAssetExportSession(asset: asset, presetName: AVAssetExportPresetPassthrough),
          session.supportedFileTypes.contains(.mov) else {
        return ["error": "AVFoundation did not offer MOV passthrough"]
    }
    do {
        try await session.export(to: url, as: .mov)
        let reopened = AVURLAsset(url: url)
        let duration = try await reopened.load(.duration)
        let tracks = try await reopened.load(.tracks)
        return ["duration": time(duration), "tracks": tracks.map { $0.mediaType.rawValue }]
    } catch {
        return ["error": text(error)]
    }
}

func probe(_ path: String, _ doExport: Bool) async -> [String: Any] {
    let asset = AVURLAsset(url: URL(fileURLWithPath: path))
    do {
        let (duration, playable, exportable, tracks) = try await asset.load(.duration, .isPlayable, .isExportable, .tracks)
        var details: [[String: Any]] = []
        for track in tracks {
            let (range, rate, language, alternateLanguage, formats, segments) = try await track.load(
                .timeRange, .nominalFrameRate, .languageCode, .extendedLanguageTag, .formatDescriptions, .segments)
            var item: [String: Any] = [
                "id": track.trackID, "type": track.mediaType.rawValue,
                "start": time(range.start), "duration": time(range.duration),
                "rate": rate, "language": language ?? "", "extendedLanguage": alternateLanguage ?? "",
                "formats": formats.map { CMFormatDescriptionGetMediaSubType($0) },
                "segments": segments.map {
                    [time($0.timeMapping.source.start), time($0.timeMapping.source.duration),
                     time($0.timeMapping.target.start), time($0.timeMapping.target.duration)]
                }
            ]
            if track.mediaType == .video || track.mediaType == .audio {
                do { item["decode"] = try read(asset, track) }
                catch { item["decode"] = ["error": text(error)] }
            }
            details.append(item)
        }
        var result: [String: Any] = ["duration": time(duration), "playable": playable, "exportable": exportable, "tracks": details]
        if doExport { result["export"] = await export(asset) }
        return result
    } catch {
        return ["error": text(error)]
    }
}

@main
struct Main {
    static func main() async throws {
        let doExport = CommandLine.arguments.contains("--export")
        for path in CommandLine.arguments.dropFirst().filter({ $0 != "--export" }) {
            let result = await probe(path, doExport)
            let encoded = try JSONSerialization.data(withJSONObject: result, options: [.sortedKeys])
            print(String(decoding: encoded, as: UTF8.self))
        }
    }
}
