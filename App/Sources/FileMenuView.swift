import SwiftUI
import UIKit

/// Native "File" tab — a host file browser over Documents/GuestData.
///
/// Not a guest process: plain SwiftUI/FileManager so it stays responsive while
/// the interpreter executes kernel instructions. Navigation uses a real
/// NavigationStack path so iOS supplies the native back button and gestures.
struct FileMenuView: View {
    @ObservedObject private var data = GuestData.shared
    @State private var stack: [URL] = []
    @State private var items: [FileItem] = []
    @State private var showNewFolder = false
    @State private var folderName = ""
    @State private var shareURL: URL?

    private var currentDir: URL { stack.last ?? data.root }

    var body: some View {
        NavigationStack(path: $stack) {
            fileList(for: data.root)
                .navigationDestination(for: URL.self) { dir in
                    fileList(for: dir)
                }
        }
        .onChange(of: stack) { items = data.list(currentDir) }
        .alert("新建文件夹", isPresented: $showNewFolder) {
            TextField("名称", text: $folderName)
            Button("取消", role: .cancel) {}
            Button("创建") {
                if data.makeFolder(in: currentDir, named: folderName) {
                    items = data.list(currentDir)
                }
            }
        }
        .sheet(isPresented: Binding(get: { shareURL != nil },
                                    set: { if !$0 { shareURL = nil } })) {
            if let url = shareURL { ShareSheet(items: [url]) }
        }
    }

    private func fileList(for dir: URL) -> some View {
        List {
            if items.isEmpty {
                ContentUnavailableView {
                    Label("空文件夹", systemImage: "folder")
                } description: {
                    Text("点右上角 + 新建文件夹")
                }
                .padding(.vertical, 16)
            } else {
                ForEach(items) { item in
                    HStack(spacing: 12) {
                        Image(systemName: item.isDirectory ? "folder.fill" : "doc.text")
                            .font(.system(size: 22))
                            .foregroundStyle(item.isDirectory ? Color.accentColor : Theme.iconInfo)
                            .frame(width: 28)
                        VStack(alignment: .leading, spacing: 2) {
                            Text(item.name)
                                .font(.subheadline)
                                .lineLimit(1)
                            Text(item.isDirectory ? "文件夹" : formatBytes(item.size))
                                .font(.caption2)
                                .foregroundStyle(.tertiary)
                        }
                        Spacer(minLength: 0)
                        if !item.isDirectory {
                            Button {
                                shareURL = item.url
                            } label: {
                                Image(systemName: "square.and.arrow.up")
                                    .frame(minWidth: 44, minHeight: 44)
                            }
                            .buttonStyle(.plain)
                            .foregroundStyle(Color.accentColor)
                            .accessibilityLabel("分享 \(item.name)")
                        }
                    }
                    .contentShape(Rectangle())
                    .onTapGesture {
                        if item.isDirectory {
                            stack.append(item.url)
                        } else {
                            shareURL = item.url
                        }
                    }
                    .swipeActions(edge: .trailing, allowsFullSwipe: false) {
                        Button(role: .destructive) {
                            if data.delete(item) { items = data.list(currentDir) }
                        } label: {
                            Label("删除", systemImage: "trash")
                        }
                    }
                }
            }
        }
        .navigationTitle(dir.lastPathComponent == "GuestData" ? "File" : dir.lastPathComponent)
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
            ToolbarItem(placement: .topBarTrailing) {
                Button {
                    folderName = ""
                    showNewFolder = true
                } label: {
                    Image(systemName: "folder.badge.plus")
                        .font(.system(size: 16, weight: .semibold))
                        .frame(minWidth: 44, minHeight: 44)
                }
                .accessibilityLabel("新建文件夹")
            }
        }
        .onAppear {
            if dir == currentDir { items = data.list(dir) }
        }
    }

    private func formatBytes(_ n: Int64) -> String {
        if n < 1024 { return "\(n) B" }
        if n < 1024 * 1024 { return String(format: "%.1f KB", Double(n) / 1024) }
        return String(format: "%.1f MB", Double(n) / 1024 / 1024)
    }
}

private struct ShareSheet: UIViewControllerRepresentable {
    let items: [Any]
    func makeUIViewController(context: Context) -> UIActivityViewController {
        UIActivityViewController(activityItems: items, applicationActivities: nil)
    }
    func updateUIViewController(_ vc: UIActivityViewController, context: Context) {}
}
