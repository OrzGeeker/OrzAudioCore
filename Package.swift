// swift-tools-version: 6.0
import PackageDescription

let package = Package(
    name: "OrzAudioCore",
    platforms: [
        .macOS(.v13),
        .iOS(.v15),
    ],
    products: [
        .library(name: "OrzAudioCore", targets: ["OrzAudioCore"]),
        .library(name: "OrzAudioCoreC", targets: ["OrzAudioKitCXX"]),
        // Bounded-ring streaming wrapper: decode thread → PCM ring → platform sink.
        .library(name: "OrzAudioCoreStream", targets: ["OrzAudioCoreStream"]),
    ],
    targets: [
        // SwiftPM intentionally provides the dependency-free builtin-lite
        // profile. Full/server profiles are distributed through CMake-built
        // binaries so every third-party decoder version stays locked.
        .target(
            name: "OrzAudioKitCXX",
            path: "Sources/OrzAudioKitCXX",
            exclude: [
                "adplug", "asap", "gme", "helpers", "openmpt", "sc68",
                "sidplayfp", "uade", "v2m",
            ],
            publicHeadersPath: "include",
            cSettings: [
                .headerSearchPath("dispatch"),
            ],
            cxxSettings: [
                .headerSearchPath("dispatch"),
            ],
            linkerSettings: [
                .linkedLibrary("m", .when(platforms: [.linux])),
            ]
        ),
        .target(
            name: "OrzAudioCore",
            dependencies: ["OrzAudioKitCXX"],
            path: "Sources/OrzAudioKit"
        ),
        // Uses the C ABI directly so the same source works in this SwiftPM
        // package (OrzAudioKitCXX) and in the XCFramework package (OrzAudioCore).
        .target(
            name: "OrzAudioCoreStream",
            dependencies: ["OrzAudioKitCXX"],
            path: "Sources/OrzAudioCoreStream"
        ),
        .testTarget(
            name: "OrzAudioCoreTests",
            dependencies: ["OrzAudioCore"],
            path: "Tests/OrzAudioCoreTests"
        ),
        .testTarget(
            name: "OrzAudioCoreStreamTests",
            dependencies: ["OrzAudioCoreStream"],
            path: "Tests/OrzAudioCoreStreamTests"
        ),
    ]
)
