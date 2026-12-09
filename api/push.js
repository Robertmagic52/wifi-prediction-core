const { MongoClient } = require("mongodb");

let cachedClient = null;
let memFallback = { value: "", ts: 0 };

async function getCollection() {
  const uri = process.env.MONGODB_URI || process.env.MONGO_URI || process.env.DATABASE_URL;
  if (!uri) return null;

  if (!cachedClient) {
    const client = new MongoClient(uri, { serverSelectionTimeoutMS: 5000 });
    await client.connect();
    cachedClient = client;
  }
  const dbName = process.env.MONGODB_DB || "wifi_prediction";
  return cachedClient.db(dbName).collection("push_values");
}

module.exports = async (req, res) => {
  res.setHeader("Cache-Control", "no-store");
  res.setHeader("Access-Control-Allow-Origin", "*");
  res.setHeader("Access-Control-Allow-Methods", "GET,POST,OPTIONS");
  res.setHeader("Access-Control-Allow-Headers", "*");

  if (req.method === "OPTIONS") return res.status(204).end();

  try {
    const col = await getCollection();
    const profileId = (req.query && req.query.profile) ? String(req.query.profile) : "default";

    // Extract incoming value from query (?value=, ?text=, ?v=) or POST body
    let incoming = "";
    if (req.query && (req.query.value !== undefined || req.query.text !== undefined || req.query.v !== undefined)) {
      incoming = String(req.query.value ?? req.query.text ?? req.query.v ?? "").trim();
    } else if (req.method === "POST") {
      if (typeof req.body === "string") {
        const s = req.body.trim();
        if (s.startsWith("{")) {
          try {
            const j = JSON.parse(s);
            incoming = String(j.value ?? j.text ?? j.prediction ?? j.message ?? "").trim();
          } catch (_) {
            incoming = s;
          }
        } else {
          incoming = s;
        }
      } else if (req.body && typeof req.body === "object") {
        incoming = String(req.body.value ?? req.body.text ?? req.body.prediction ?? req.body.message ?? "").trim();
      }
    }

    // Write new value if provided
    if (incoming.length > 0) {
      const ts = Date.now();
      memFallback = { value: incoming, ts };
      if (col) {
        await col.updateOne(
          { _id: profileId },
          { $set: { value: incoming, ts, updatedAt: new Date() } },
          { upsert: true }
        );
      }
      return res.status(200).json({ ok: true, saved: true, value: incoming, ts });
    }

    // Otherwise return latest stored value
    if (col) {
      const doc = await col.findOne({ _id: profileId });
      return res.status(200).json({
        ok: true,
        value: doc ? (doc.value || "") : "",
        ts: doc ? (doc.ts || 0) : 0
      });
    }

    return res.status(200).json({ ok: true, value: memFallback.value, ts: memFallback.ts });
  } catch (err) {
    return res.status(500).json({ ok: false, error: err.message });
  }
};
