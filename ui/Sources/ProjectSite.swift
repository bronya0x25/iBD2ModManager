import Foundation

enum ProjectSite: String, CaseIterable {
    case gitlab = "GitLab"
    case github = "GitHub"

    var patcherURL: URL {
        switch self {
        case .gitlab: return URL(string: "https://bronya0x25.gitlab.io/iBD2ModManager/")!
        case .github: return URL(string: "https://bronya0x25.github.io/iBD2ModManager/")!
        }
    }

    var manifestURL: URL { patcherURL.appendingPathComponent("versions.json") }

    // GitLab Pages handles web/_redirects. GitHub Pages has no wildcard redirect for future tags.
    var repositoryURL: URL {
        switch self {
        case .gitlab: return patcherURL.appendingPathComponent("source")
        case .github: return URL(string: "https://github.com/bronya0x25/iBD2ModManager")!
        }
    }

    func releaseURL(_ version: String) -> URL {
        switch self {
        case .gitlab: return patcherURL.appendingPathComponent("release/v\(version)")
        case .github: return repositoryURL.appendingPathComponent("releases/tag/v\(version)")
        }
    }
}
