# Shopify Migrator

A Windows desktop app that copies products from one Shopify store to another.

## Connect a store

Do this once for each store.

1. In the [Shopify Dev Dashboard](https://dev.shopify.com/dashboard), create an app and give it these access scopes:
   `write_products, write_files, read_metaobjects, read_metaobject_definitions, read_content`.
   To set stock quantities in a store, also give it `write_inventory` and `read_locations`.
   To publish products to a store's sales channels, also give it `write_publications`.
   A store you only copy *from* can use `read_products` and `read_files` instead of the two `write_` scopes.
2. Install the app on the store. The app and the store must belong to the same Shopify organization.
3. Copy the Client ID and Client secret from the app's settings.
4. In Shopify Migrator, open **Manage stores > Add store**, paste them in and press **Test connection**.
   It tells you if a scope is missing.

Custom apps made before 2026 have a permanent `shpat_` token. Choose **Access token** for those.

Secrets are encrypted for your Windows account and stored in `%APPDATA%\ShopifyMigrator\stores.json`.

## Move stores to another PC

Open **Manage stores > Export** and save the file, then use **Import** on the other PC.

- With a password, the secrets are included and encrypted. A forgotten password cannot be recovered.
- Without a password, the secrets are left out and must be entered again after importing.
- Importing never changes a store that is already in the list (matched by its address).

## What is copied

Text, SEO, tags, category, options, variants, prices, costs, SKUs, barcodes, weights, customs data, images, videos,
3D models, manual collections, and product and variant metafields with their definitions.

- New products arrive as **drafts**, unless **Set as active** is ticked. That also activates existing products when they
  are updated.
- Products whose handle already exists are skipped, unless **Update products** is ticked. An update replaces the
  product's details, variants and images. It keeps the stock, the status (unless **Set as active** is ticked), and metafields and collections that only
  the target has.
- Links to products, collections, metaobjects, pages and articles are matched by handle. Links without a match are
  listed in the report.

- Stock is set only if you tick **Set stock of new products to**. Every variant gets the amount you enter (1,000 unless
  you change it) at the target location you choose. Variants that do not track quantity are left alone, and products
  that already exist keep their own stock.

- Copied products are in no sales channel, so checkout links to them do not work, unless you tick **Publish to** and choose
  the target store's channels. That also publishes existing products when they are updated. A draft only becomes available
  there once it is active.

Not copied: the source's own stock quantities, its choice of sales channels, markets and translations, selling plans, bundle contents, reviews,
orders, collections or metaobjects themselves, and metafields that belong to other apps.

## Build

Open the folder in CLion and run `ShopifyMigrator`. It needs Qt 6 for MinGW in `C:\Qt\6.12.1\mingw_64`, or pass
`-DCMAKE_PREFIX_PATH=<your Qt folder>`. The tests use a local fake Shopify server: run `ctest -j4` in the build folder.

## Make an installer

Install [Inno Setup 6](https://jrsoftware.org/isdl.php) once, then run this in the project folder:

    powershell -ExecutionPolicy Bypass -File installer\build.ps1

It builds and tests a release version and writes `dist\ShopifyMigratorSetup-<version>.exe`. For each new version, raise
`VERSION` in `CMakeLists.txt` first. Installing over an older version keeps the saved stores.
