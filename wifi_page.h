// Web page served by the Wi-Fi transfer screen (wifi_transfer.ino).
//
// The whole page (HTML, CSS and JavaScript) is one C++ raw string literal with
// the delimiter "rawliteral": everything inside it is sent to the browser
// exactly as written. PROGMEM keeps it in flash instead of RAM.
//
// The page talks to three endpoints in wifi_transfer.ino:
//   GET  /api/books               -> handleBookList     (JSON: free space + books)
//   POST /api/upload?book=<name>  -> handleUploadChunk / handleUploadDone
//   POST /api/delete?book=<name>  -> handleDelete
//
// Kept in a .h file (not a .ino tab) so the Arduino IDE doesn't try to parse it.
#pragma once

const char WIFI_PAGE[] PROGMEM = R"rawliteral(
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>Annie Audio</title>

  <style>
    /* ---- Colours: light by default, dark if the device prefers it ---- */
    :root {
      --bg: #f6f5f2;
      --card: #fff;
      --text: #1d1d1f;
      --dim: #6b6b70;
      --line: #e2e0da;
      --accent: #0a7d8c;
      --danger: #b3261e;
    }
    @media (prefers-color-scheme: dark) {
      :root {
        --bg: #141416;
        --card: #1f1f23;
        --text: #ececef;
        --dim: #9a9aa2;
        --line: #2e2e34;
        --accent: #4cc3d1;
        --danger: #ff8a80;
      }
    }

    /* ---- Page layout ---- */
    * { box-sizing: border-box; }
    body {
      margin: 0;
      font: 16px/1.45 system-ui, -apple-system, "Segoe UI", Roboto, sans-serif;
      background: var(--bg);
      color: var(--text);
    }
    main { max-width: 640px; margin: 0 auto; padding: 16px; }
    h1 { font-size: 1.4rem; margin: 8px 0 2px; }
    h2 { font-size: 1.05rem; margin: 0 0 10px; }
    .sub { color: var(--dim); font-size: .9rem; margin-bottom: 16px; }
    .meta { color: var(--dim); font-size: .85rem; }
    section {
      background: var(--card);
      border: 1px solid var(--line);
      border-radius: 12px;
      padding: 16px;
      margin-bottom: 16px;
    }

    /* ---- Form controls ---- */
    label { display: block; font-size: .9rem; color: var(--dim); margin: 0 0 4px; }
    input[type=text] {
      width: 100%;
      padding: 10px;
      border: 1px solid var(--line);
      border-radius: 8px;
      background: var(--bg);
      color: var(--text);
      font: inherit;
    }
    .row { display: flex; gap: 8px; flex-wrap: wrap; margin-top: 12px; }
    button, .pick {
      font: inherit;
      font-size: .95rem;
      padding: 10px 14px;
      border-radius: 8px;
      border: 1px solid var(--line);
      background: var(--bg);
      color: var(--text);
      cursor: pointer;
      margin: 0;
    }
    .pick input { display: none; }   /* the label is the button; the file input stays hidden */
    .primary { background: var(--accent); border-color: var(--accent); color: #fff; }
    .small { padding: 6px 10px; font-size: .85rem; }
    .danger { color: var(--danger); }
    button:disabled { opacity: .5; cursor: default; }

    /* ---- Upload progress ---- */
    .bar { height: 8px; background: var(--line); border-radius: 4px; overflow: hidden; margin-top: 12px; }
    .bar > div { height: 100%; width: 0; background: var(--accent); transition: width .2s; }
    #status { font-size: .9rem; color: var(--dim); margin-top: 8px; min-height: 1.2em; overflow-wrap: anywhere; }

    /* ---- Book list ---- */
    ul { list-style: none; margin: 0; padding: 0; }
    li { display: flex; align-items: center; gap: 8px; padding: 10px 0; border-top: 1px solid var(--line); }
    li:first-child { border-top: 0; }
    .name { flex: 1; min-width: 0; overflow-wrap: anywhere; }
  </style>
</head>

<body>
<main>
  <h1>Annie Audio</h1>
  <div class="sub" id="space">Loading&hellip;</div>

  <!-- Add a book: name, file / folder pickers, upload button and progress -->
  <section>
    <h2>Add a book</h2>
    <label for="book">Book name (shown on the player)</label>
    <input type="text" id="book" maxlength="60" placeholder="e.g. Anna Karenina" autocomplete="off">

    <div class="row">
      <label class="pick">Choose MP3 files
        <input type="file" id="files" accept=".mp3,audio/mpeg" multiple>
      </label>
      <label class="pick">Choose a folder
        <input type="file" id="folder" webkitdirectory>
      </label>
    </div>
    <div id="chosen" class="meta" style="margin-top: 8px"></div>

    <div class="row">
      <button class="primary" id="upload" disabled>Upload</button>
    </div>
    <div class="bar"><div id="progress"></div></div>
    <div id="status"></div>
  </section>

  <!-- Books already on the card; filled in by loadBooks() -->
  <section>
    <h2>Books on the player</h2>
    <ul id="list"><li class="meta">Loading&hellip;</li></ul>
  </section>
</main>

<script>
  // ---- State ----
  let pickedFiles = [];   // MP3 files chosen for upload, sorted
  let uploading = false;
  let freeBytes = 0;      // free space on the card, from /api/books

  // ---- Helpers ----
  const el = id => document.getElementById(id);

  function formatSize(bytes) {
    if (bytes >= 1073741824) return (bytes / 1073741824).toFixed(1) + ' GB';
    return (bytes / 1048576).toFixed(bytes < 10485760 ? 1 : 0) + ' MB';
  }

  function plural(n, word) {
    return n + ' ' + word + (n == 1 ? '' : 's');
  }

  // Make text safe to put inside HTML (book names come from the card)
  function escapeHtml(text) {
    return text.replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
  }

  // ---- Book list: GET /api/books -> {"free":..,"total":..,"books":[{name,files,bytes}]} ----
  async function loadBooks() {
    try {
      const data = await (await fetch('/api/books')).json();
      freeBytes = data.free;
      el('space').textContent = formatSize(data.free) + ' free of ' + formatSize(data.total);

      const list = el('list');
      if (!data.books.length) {
        list.innerHTML = '<li class="meta">No books yet.</li>';
        return;
      }
      list.innerHTML = data.books.map((book, i) => `
        <li>
          <div class="name">
            ${escapeHtml(book.name)}
            <div class="meta">${plural(book.files, 'file')} &middot; ${formatSize(book.bytes)}</div>
          </div>
          <button class="small" data-add="${i}">Add files</button>
          <button class="small danger" data-delete="${i}">Delete</button>
        </li>`).join('');

      // "Add files": put the book's name in the form, so the upload goes into that folder
      list.querySelectorAll('[data-add]').forEach(button => button.onclick = () => {
        el('book').value = data.books[button.dataset.add].name;
        updateUploadButton();
        el('book').scrollIntoView({ behavior: 'smooth' });
      });
      list.querySelectorAll('[data-delete]').forEach(button => button.onclick = () =>
        deleteBook(data.books[button.dataset.delete].name));
    } catch (e) {
      el('space').textContent = "Can't reach the player. Is it still on the Add Books screen?";
    }
  }

  // ---- Choosing files: keep the MP3s, sort them like the player does ("2" before "10") ----
  function chooseFiles(fileList) {
    const all = [...fileList];
    pickedFiles = all
      .filter(f => /\.mp3$/i.test(f.name) && !f.name.startsWith('.'))
      .sort((a, b) => a.name.localeCompare(b.name, undefined, { numeric: true, sensitivity: 'base' }));

    // A chosen folder gives its name to the book, unless one was typed already
    if (!el('book').value.trim() && all.length && all[0].webkitRelativePath) {
      el('book').value = all[0].webkitRelativePath.split('/')[0];
    }

    const total = pickedFiles.reduce((sum, f) => sum + f.size, 0);
    const skipped = all.length - pickedFiles.length;
    if (pickedFiles.length) {
      el('chosen').textContent = plural(pickedFiles.length, 'MP3 file') + ', ' + formatSize(total) +
        (skipped ? ' (' + plural(skipped, 'other file') + ' skipped)' : '');
    } else {
      el('chosen').textContent = all.length ? 'No MP3 files in that selection.' : '';
    }
    updateUploadButton();
  }

  function updateUploadButton() {
    el('upload').disabled = uploading || !pickedFiles.length || !el('book').value.trim();
  }

  el('files').onchange = e => chooseFiles(e.target.files);
  el('folder').onchange = e => chooseFiles(e.target.files);
  el('book').oninput = updateUploadButton;

  // ---- Upload one file: POST /api/upload?book=<name>, multipart form ----
  // XMLHttpRequest rather than fetch(), because only it reports upload progress.
  function uploadFile(bookName, file, onProgress) {
    return new Promise((resolve, reject) => {
      const request = new XMLHttpRequest();
      request.open('POST', '/api/upload?book=' + encodeURIComponent(bookName));
      request.upload.onprogress = e => onProgress(Math.min(e.loaded, file.size));
      request.onload = () => request.status == 200
        ? resolve()
        : reject(request.responseText || 'error ' + request.status);
      request.onerror = () => reject('lost the connection to the player');

      const form = new FormData();
      form.append('file', file, file.name);
      request.send(form);
    });
  }

  const UPLOAD_ATTEMPTS = 3;   // a file that fails is sent again, up to this many times in all
  const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));

  // Files of this book already on the card: { name: size }
  async function filesOnCard(bookName) {
    try {
      const data = await (await fetch('/api/files?book=' + encodeURIComponent(bookName))).json();
      const sizes = {};
      data.files.forEach(f => sizes[f.name] = f.size);
      return sizes;
    } catch (e) {
      return {};   // can't tell: send everything
    }
  }

  // ---- Upload button: send the chosen files one after another ----
  el('upload').onclick = async () => {
    const bookName = el('book').value.trim();
    if (/[\\/:*?"<>|]/.test(bookName) || bookName.startsWith('.')) {
      alert('The book name can\'t contain \\ / : * ? " < > | or start with a dot.');
      return;
    }

    uploading = true;
    updateUploadButton();
    el('status').textContent = 'Checking what is already on the player…';

    // Skip files already on the card with the same size, so an interrupted
    // upload carries on where it stopped
    const onCard = await filesOnCard(bookName);
    const toSend = pickedFiles.filter(f => onCard[f.name] !== f.size);
    const alreadyThere = pickedFiles.length - toSend.length;
    const total = toSend.reduce((sum, f) => sum + f.size, 0);

    if (!toSend.length) {
      el('status').textContent = 'All ' + plural(pickedFiles.length, 'file') + ' are already on the player.';
      uploading = false;
      updateUploadButton();
      return;
    }
    if (total > freeBytes && !confirm('These files may not fit on the card. Try anyway?')) {
      el('status').textContent = '';
      uploading = false;
      updateUploadButton();
      return;
    }

    let doneBytes = 0;
    const startTime = Date.now();

    try {
      for (let i = 0; i < toSend.length; i++) {
        const file = toSend[i];
        for (let attempt = 1; ; attempt++) {
          try {
            await uploadFile(bookName, file, sentBytes => {
              const bytes = doneBytes + sentBytes;
              const seconds = (Date.now() - startTime) / 1000;
              const rate = bytes / seconds;   // bytes per second
              el('progress').style.width = (100 * bytes / total) + '%';
              let text = 'File ' + (i + 1) + ' of ' + toSend.length + ': ' + file.name;
              if (attempt > 1) text += ' (try ' + attempt + ')';
              if (seconds > 3) {   // wait a moment before showing speed, so it settles
                const minutesLeft = Math.max(1, Math.ceil((total - bytes) / rate / 60));
                text += ' · ' + Math.round(rate / 1024) + ' KB/s, about ' + minutesLeft + ' min left';
              }
              el('status').textContent = text;
            });
            break;   // this file is done
          } catch (e) {
            if (attempt >= UPLOAD_ATTEMPTS) throw file.name + ': ' + e;
            el('status').textContent = file.name + ': ' + e + '. Trying again…';
            await sleep(2000);
          }
        }
        doneBytes += file.size;
      }

      el('progress').style.width = '100%';
      el('status').textContent = 'Done: ' + plural(toSend.length, 'file') +
        ' added to “' + bookName + '”' +
        (alreadyThere ? ' (' + alreadyThere + ' already there).' : '.');
      // Clear the form for the next book
      pickedFiles = [];
      el('files').value = '';
      el('folder').value = '';
      el('chosen').textContent = '';
      el('book').value = '';
    } catch (e) {
      el('status').textContent = 'Upload stopped: ' + e +
        '. Press Upload again to carry on; files already sent are skipped.';
    }

    uploading = false;
    updateUploadButton();
    loadBooks();
  };

  // ---- Delete a book: POST /api/delete?book=<name> ----
  async function deleteBook(name) {
    if (!confirm('Delete “' + name + '” from the player? This can\'t be undone.')) return;
    const response = await fetch('/api/delete?book=' + encodeURIComponent(name), { method: 'POST' });
    if (!response.ok) alert('Delete failed: ' + await response.text());
    loadBooks();
  }

  loadBooks();
</script>
</body>
</html>
)rawliteral";
