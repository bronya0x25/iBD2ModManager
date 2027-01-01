import Foundation

/// A cached versions.json belongs to the site that served it, regardless of its optional "page" field.
struct UpdateFeed {
    let site: ProjectSite
    let etag: String?
    let text: String
    let manifest: UpdateManifest

    init(site: ProjectSite, etag: String?, text: String) throws {
        self.site = site
        self.etag = etag
        self.text = text
        manifest = try UpdateManifest(data: Data(text.utf8))
    }

    struct InvalidResponse: Error {
        let reason: String
    }

    private static let timeout: TimeInterval = 15
    private static let session: URLSession = {
        let c = URLSessionConfiguration.ephemeral
        c.httpCookieAcceptPolicy = .never
        c.httpShouldSetCookies = false
        c.httpCookieStorage = nil
        c.urlCredentialStorage = nil
        c.urlCache = nil
        c.requestCachePolicy = .reloadIgnoringLocalCacheData
        c.timeoutIntervalForRequest = timeout
        c.timeoutIntervalForResource = timeout
        return URLSession(configuration: c)
    }()

    static func fetch(cached: UpdateFeed?,
                      load: (URLRequest) async throws -> (Data, URLResponse) = { try await session.data(for: $0) },
                      onFallback: (Error) -> Void) async throws -> UpdateFeed {
        func read(_ site: ProjectSite) async throws -> UpdateFeed {
            var request = URLRequest(url: site.manifestURL, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: timeout)
            request.httpShouldHandleCookies = false
            request.setValue("iBD2ModManager", forHTTPHeaderField: "User-Agent")
            request.setValue("en", forHTTPHeaderField: "Accept-Language")
            request.setValue("application/json", forHTTPHeaderField: "Accept")
            let etag = cached?.site == site ? cached?.etag : nil
            request.setValue(etag, forHTTPHeaderField: "If-None-Match")

            let (data, response) = try await load(request)
            let http = response as? HTTPURLResponse
            let status = http?.statusCode ?? 0
            if status == 304, etag != nil, let cached { return cached }
            guard status == 200 else { throw InvalidResponse(reason: "HTTP \(status)") }
            guard !data.isEmpty else { throw InvalidResponse(reason: "HTTP 200 with an empty body") }
            guard data.count <= 2 << 20 else { throw InvalidResponse(reason: "versions.json too large (\(data.count / 1024) KiB)") }
            guard let text = String(data: data, encoding: .utf8) else { throw InvalidResponse(reason: "versions.json is not UTF-8") }
            return try UpdateFeed(site: site, etag: http?.value(forHTTPHeaderField: "ETag"), text: text)
        }

        do { return try await read(.gitlab) }
        catch {
            onFallback(error)
            return try await read(.github)
        }
    }
}
