const { MongoClient } = require("mongodb");

let cachedClient = null;

async function getCollection() {
  const uri = process.env.MONGODB_URI || process.env.MONGO_URI || process.env.DATABASE_URL;
  if (!uri) return null;

  if (!cachedClient) {
    const client = new MongoClient(uri, { serverSelectionTimeoutMS: 5000 });
    await client.connect();
    cachedClient = client;
  }
  const dbName = process.env.MONGODB_DB || "wifi_prediction";
  return cachedClient.db(dbName).collection("settings");
}

module.exports = async (req, res) => {
  res.setHeader("Cache-Control", "no-store");

  try {
    const col = await getCollection();
    if (!col) {
      return res.status(200).json({ ok: false, configured: false, error: "MONGODB_URI not set" });
    }

    const profileId = (req.query && req.query.profile) ? String(req.query.profile) : "default";

    if (req.method === "GET") {
      const doc = await col.findOne({ _id: profileId });
      return res.status(200).json({ ok: true, configured: true, settings: doc ? doc.settings : null });
    }

    if (req.method === "POST") {
      const body = typeof req.body === "string" ? JSON.parse(req.body) : (req.body || {});
      const settings = body.settings || body;
      await col.updateOne(
        { _id: profileId },
        { $set: { settings, updatedAt: new Date() } },
        { upsert: true }
      );
      return res.status(200).json({ ok: true, configured: true });
    }

    return res.status(405).json({ ok: false, error: "Method not allowed" });
  } catch (err) {
    return res.status(500).json({ ok: false, error: err.message });
  }
};
