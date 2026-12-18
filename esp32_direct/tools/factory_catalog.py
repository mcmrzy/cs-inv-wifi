"""Engineering records and the durable queue for the management model registry."""

import contextlib
import hashlib
import json
import re
import sqlite3
from pathlib import PurePath
from urllib.error import HTTPError, URLError
from urllib.request import HTTPRedirectHandler, ProxyHandler, Request, build_opener
from uuid import uuid4

from factory_station import encode, now, write_text


BOARD_FILES = frozenset(('schematic', 'pcb', 'placement', 'gerber', 'bom', 'purchase', 'other'))
PRODUCT_FILES = frozenset(('structure', 'wiring', 'supplier', 'appearance', 'bom', 'registers', 'other'))
CODE = re.compile(r'[A-Z0-9][A-Z0-9._-]{0,49}')
FILE_ID = re.compile(r'[a-f0-9]{32}')
IMAGE_LIMIT = 2 * 1024 * 1024


def model_code(value):
    value = write_text(value, '型号代码', 50, required=True).upper()
    if not CODE.fullmatch(value):
        raise ValueError('型号代码使用英文字母、数字、点、下划线或短横线，并以字母或数字开头')
    return value


def safe_name(value):
    name = PurePath(write_text(value, '文件名', 200, required=True).replace('\\', '/')).name
    if name in ('', '.', '..') or any(ord(char) < 32 for char in name):
        raise ValueError('文件名无效')
    return name


def image_type(data):
    if len(data) <= IMAGE_LIMIT:
        if data.startswith(b'\x89PNG\r\n\x1a\n'):
            return 'image/png'
        if data.startswith(b'\xff\xd8\xff'):
            return 'image/jpeg'
        if data[:4] == b'RIFF' and data[8:12] == b'WEBP':
            return 'image/webp'
    raise ValueError('外观图片请选择 2 MB 以内的 PNG、JPEG 或 WebP')


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


class Catalog:
    def __init__(self, path):
        self.path = path
        with self.connect() as db:
            db.executescript('''
                CREATE TABLE IF NOT EXISTS boards (
                    id INTEGER PRIMARY KEY, model TEXT NOT NULL UNIQUE COLLATE NOCASE,
                    notes TEXT NOT NULL, updated_at TEXT NOT NULL);
                CREATE TABLE IF NOT EXISTS board_versions (
                    id INTEGER PRIMARY KEY, board_id INTEGER NOT NULL REFERENCES boards(id),
                    version TEXT NOT NULL COLLATE NOCASE, notes TEXT NOT NULL, updated_at TEXT NOT NULL,
                    UNIQUE(board_id, version));
                CREATE TABLE IF NOT EXISTS products (
                    id INTEGER PRIMARY KEY, code TEXT NOT NULL UNIQUE, kind TEXT NOT NULL,
                    name TEXT NOT NULL, notes TEXT NOT NULL, supplier TEXT NOT NULL,
                    revision INTEGER NOT NULL, synced_revision INTEGER NOT NULL DEFAULT 0,
                    sync_error TEXT NOT NULL DEFAULT '', updated_at TEXT NOT NULL);
                CREATE TABLE IF NOT EXISTS product_boards (
                    product_id INTEGER NOT NULL REFERENCES products(id),
                    version_id INTEGER NOT NULL REFERENCES board_versions(id), quantity INTEGER NOT NULL,
                    PRIMARY KEY(product_id, version_id));
                CREATE TABLE IF NOT EXISTS catalog_files (
                    id TEXT PRIMARY KEY, board_version_id INTEGER REFERENCES board_versions(id),
                    product_id INTEGER REFERENCES products(id), kind TEXT NOT NULL, name TEXT NOT NULL,
                    content_type TEXT NOT NULL, size INTEGER NOT NULL, sha256 TEXT NOT NULL,
                    created_at TEXT NOT NULL, data BLOB NOT NULL,
                    CHECK ((board_version_id IS NULL) <> (product_id IS NULL)));
                CREATE INDEX IF NOT EXISTS files_board_version ON catalog_files(board_version_id);
                CREATE INDEX IF NOT EXISTS files_product ON catalog_files(product_id);
                CREATE TABLE IF NOT EXISTS component_orders (
                    id INTEGER PRIMARY KEY, version_id INTEGER NOT NULL REFERENCES board_versions(id),
                    part TEXT NOT NULL, supplier TEXT NOT NULL, reference TEXT NOT NULL,
                    quantity INTEGER NOT NULL, notes TEXT NOT NULL, updated_at TEXT NOT NULL,
                    UNIQUE(version_id,part,supplier,reference));
            ''')

    @contextlib.contextmanager
    def connect(self):
        with contextlib.closing(sqlite3.connect(self.path, timeout=10)) as db:
            db.row_factory = sqlite3.Row
            db.execute('PRAGMA foreign_keys=ON')
            with db:
                yield db

    def save_board(self, data):
        model = write_text(data.get('model'), '板卡型号', 120, required=True)
        if any(ord(char) < 32 for char in model):
            raise ValueError('板卡型号须为单行文字')
        notes = write_text(data.get('notes', ''), '板卡备注', 10000)
        with self.connect() as db:
            db.execute('BEGIN IMMEDIATE')
            existing = db.execute('SELECT id FROM boards WHERE model=?', (model,)).fetchone()
            self.verify_edit(data.get('id'), existing, '板卡型号')
            db.execute('''INSERT INTO boards(model,notes,updated_at) VALUES (?,?,?)
                ON CONFLICT(model) DO UPDATE SET notes=excluded.notes,updated_at=excluded.updated_at''',
                       (model, notes, now()))
            return {'id': db.execute('SELECT id FROM boards WHERE model=?', (model,)).fetchone()[0]}

    def save_version(self, data):
        board = self.identifier(data.get('board_id'))
        version = write_text(data.get('version'), '板卡版本', 80, required=True)
        if any(ord(char) < 32 for char in version):
            raise ValueError('板卡版本须为单行文字')
        notes = write_text(data.get('notes', ''), '板卡版本备注', 10000)
        with self.connect() as db:
            db.execute('BEGIN IMMEDIATE')
            if not db.execute('SELECT 1 FROM boards WHERE id=?', (board,)).fetchone():
                raise ValueError('请选择已登记的板卡')
            existing = db.execute('SELECT id FROM board_versions WHERE board_id=? AND version=?', (board, version)).fetchone()
            self.verify_edit(data.get('id'), existing, '板卡版本')
            db.execute('''INSERT INTO board_versions(board_id,version,notes,updated_at) VALUES (?,?,?,?)
                ON CONFLICT(board_id,version) DO UPDATE SET notes=excluded.notes,updated_at=excluded.updated_at''',
                       (board, version, notes, now()))
            return {'id': db.execute('SELECT id FROM board_versions WHERE board_id=? AND version=?',
                                     (board, version)).fetchone()[0]}

    @staticmethod
    def identifier(value):
        if type(value) is not int or not 0 < value < 2**63:
            raise ValueError('请选择有效的档案')
        return value

    def verify_edit(self, selected, row, label):
        if selected is None:
            if row:
                raise ValueError(f'{label}已存在，请先选中对应档案再编辑')
        elif not row or self.identifier(selected) != row['id']:
            raise ValueError(f'{label}与所选档案不一致')

    def save_product(self, data):
        code = model_code(data.get('code'))
        kind = data.get('kind')
        if kind not in ('inverter', 'battery'):
            raise ValueError('请选择逆变器或电池包')
        name = write_text(data.get('name'), '整机名称', 100, required=True)
        supplier = write_text(data.get('supplier', ''), '供应商', 2000)
        notes = write_text(data.get('notes', ''), '整机备注', 10000)
        items = data.get('boards')
        if not isinstance(items, list) or not items or len(items) > 250:
            raise ValueError('请选择至少一个板卡版本，最多 250 项')
        parts = {}
        for item in items:
            if not isinstance(item, dict):
                raise ValueError('板卡组合格式无效')
            version = self.identifier(item.get('version_id'))
            qty = self.identifier(item.get('quantity'))
            if qty > 9999 or version in parts:
                raise ValueError('板卡版本须唯一，每项数量须为 1 至 9999')
            parts[version] = qty
        with self.connect() as db:
            db.execute('BEGIN IMMEDIATE')
            marks = ','.join('?' for _ in parts)
            count = db.execute(f'SELECT count(*) FROM board_versions WHERE id IN ({marks})', tuple(parts)).fetchone()[0]
            if count != len(parts):
                raise ValueError('整机组合包含未登记的板卡版本')
            current = db.execute('SELECT id,kind FROM products WHERE code=?', (code,)).fetchone()
            self.verify_edit(data.get('id'), current, '整机型号')
            if current and current['kind'] != kind:
                raise ValueError('这个整机型号已用于另一种产品类别')
            product = db.execute('''INSERT INTO products(code,kind,name,notes,supplier,revision,updated_at)
                VALUES (?,?,?,?,?,1,?) ON CONFLICT(code) DO UPDATE SET name=excluded.name,notes=excluded.notes,
                supplier=excluded.supplier,revision=products.revision+1,sync_error='',updated_at=excluded.updated_at
                RETURNING id''', (code, kind, name, notes, supplier, now())).fetchone()[0]
            db.execute('DELETE FROM product_boards WHERE product_id=?', (product,))
            db.executemany('INSERT INTO product_boards VALUES (?,?,?)',
                           ((product, version, qty) for version, qty in parts.items()))
        return {'id': product}

    def save_component_order(self, data):
        version = self.identifier(data.get('version_id'))
        part = write_text(data.get('part'), '元器件料号', 150, required=True)
        supplier = write_text(data.get('supplier'), '供应商', 150, required=True)
        reference = write_text(data.get('reference'), '订单号', 150, required=True)
        quantity = self.identifier(data.get('quantity'))
        if quantity > 1_000_000_000:
            raise ValueError('采购数量超出范围')
        notes = write_text(data.get('notes', ''), '下单备注', 2000)
        with self.connect() as db:
            db.execute('BEGIN IMMEDIATE')
            if not db.execute('SELECT 1 FROM board_versions WHERE id=?', (version,)).fetchone():
                raise ValueError('请选择已登记的板卡版本')
            order = db.execute('''INSERT INTO component_orders(version_id,part,supplier,reference,quantity,notes,updated_at)
                VALUES (?,?,?,?,?,?,?) ON CONFLICT(version_id,part,supplier,reference) DO UPDATE SET
                quantity=excluded.quantity,notes=excluded.notes,updated_at=excluded.updated_at RETURNING id''',
                               (version, part, supplier, reference, quantity, notes, now())).fetchone()[0]
        return {'id': order}

    def summary(self, *, private=False):
        with self.connect() as db:
            db.execute('BEGIN')
            if not private:
                return {
                    'boards': [dict(row) for row in db.execute('SELECT id,model FROM boards ORDER BY model')],
                    'versions': [dict(row) for row in db.execute('SELECT id,board_id,version FROM board_versions ORDER BY version')],
                    'products': [dict(row) for row in db.execute('SELECT id,code,name,kind FROM products ORDER BY code')],
                    'parts': [dict(row) for row in db.execute('SELECT product_id,version_id FROM product_boards')],
                }
            return {
                'boards': [dict(row) for row in db.execute('SELECT * FROM boards ORDER BY model')],
                'versions': [dict(row) for row in db.execute('SELECT * FROM board_versions ORDER BY version')],
                'products': [dict(row) for row in db.execute('SELECT * FROM products ORDER BY code')],
                'parts': [dict(row) for row in db.execute('SELECT * FROM product_boards')],
                'orders': [dict(row) for row in db.execute('SELECT * FROM component_orders ORDER BY updated_at DESC')],
                'files': [dict(row) for row in db.execute('''SELECT id,board_version_id,product_id,kind,name,
                    content_type,size,sha256,created_at FROM catalog_files ORDER BY created_at DESC''')],
            }

    def production_labels(self, revision_id, device_model):
        if not revision_id:
            return {}
        with self.connect() as db:
            db.execute('BEGIN')
            row = db.execute('''SELECT b.model,v.version FROM board_versions v JOIN boards b ON b.id=v.board_id
                WHERE v.id=?''', (self.identifier(revision_id),)).fetchone()
            if not row:
                raise ValueError('请选择已登记的板卡版本')
            product = db.execute('SELECT id FROM products WHERE code=?', (device_model,)).fetchone()
            if product and not db.execute('SELECT 1 FROM product_boards WHERE product_id=? AND version_id=?',
                                          (product['id'], revision_id)).fetchone():
                raise ValueError('所选板卡版本未列入此整机的板卡组合')
        return {'board_model': row['model'], 'board_version': row['version']}

    def upload(self, scope, owner, kind, name, data):
        is_board = scope == 'board'
        if scope not in ('board', 'product') or kind not in (BOARD_FILES if is_board else PRODUCT_FILES):
            raise ValueError('请选择有效的附件类别')
        if not data:
            raise ValueError('请选择非空文件')
        name = safe_name(name)
        mime = image_type(data) if kind == 'appearance' else 'application/octet-stream'
        owner = self.identifier(owner)
        key = uuid4().hex
        table = 'board_versions' if is_board else 'products'
        version_id, product_id = (owner, None) if is_board else (None, owner)
        digest = hashlib.sha256(data).hexdigest()
        with self.connect() as db:
            db.execute('BEGIN IMMEDIATE')
            if not db.execute(f'SELECT 1 FROM {table} WHERE id=?', (owner,)).fetchone():
                raise ValueError('请先保存对应的档案')
            existing = db.execute('''SELECT id FROM catalog_files WHERE board_version_id IS ? AND product_id IS ?
                AND kind=? AND name=? AND sha256=?''', (version_id, product_id, kind, name, digest)).fetchone()
            if existing:
                return {'id': existing['id']}
            db.execute('INSERT INTO catalog_files VALUES (?,?,?,?,?,?,?,?,?,?)',
                       (key, version_id, product_id, kind, name, mime, len(data), digest, now(), data))
        return {'id': key}

    def file(self, key):
        if not FILE_ID.fullmatch(key or ''):
            raise FileNotFoundError(key)
        with self.connect() as db:
            file = db.execute('SELECT name,content_type,data FROM catalog_files WHERE id=?', (key,)).fetchone()
            if not file:
                raise FileNotFoundError(key)
            return file['name'], file['content_type'], file['data']

    def sync_once(self, url, token):
        with self.connect() as db:
            queue = db.execute('''SELECT id,code,kind,name,revision FROM products
                WHERE synced_revision<revision ORDER BY id''').fetchall()
        opener = build_opener(ProxyHandler({}), NoRedirect())
        for row in queue:
            error = ''
            payload = {key: row[key] for key in ('code', 'kind', 'name', 'revision')}
            request = Request(url, data=encode(payload).encode('utf-8'), method='POST',
                              headers={'Content-Type': 'application/json', 'X-Factory-Catalog-Token': token})
            try:
                with opener.open(request, timeout=4) as response:
                    result = json.load(response)
                    if not isinstance(result, dict) or result.get('code') != payload['code'] or not result.get('accepted'):
                        raise ValueError('未收到管理后台的同步确认')
            except HTTPError as failure:
                if failure.code == 409:
                    error = '型号同步冲突，请核对管理后台的型号类别或生命周期状态'
                else:
                    error = f'管理后台返回 HTTP {failure.code}'
                failure.close()
            except (URLError, OSError, ValueError):
                error = '管理后台暂时不可用，工位会自动重试'
            with self.connect() as db:
                if error:
                    db.execute('UPDATE products SET sync_error=? WHERE id=? AND revision=?',
                               (error, row['id'], row['revision']))
                else:
                    db.execute('UPDATE products SET synced_revision=max(synced_revision,?),sync_error=\'\' WHERE id=?',
                               (row['revision'], row['id']))
