#pragma once
// Every request this app sends, for Admin API 2026-10.
// Page sizes keep each request under Shopify's limit of 1,000 cost points.

#define GQL_MEDIA_FIELDS R"gql(
  ... on MediaImage { image { url } imageSource: originalSource { fileSize } }
  ... on ExternalVideo { originUrl }
  ... on Video { filename videoSource: originalSource { url mimeType fileSize } }
  ... on Model3d { filename modelSource: originalSource { url mimeType fileSize: filesize } }
)gql"

inline constexpr auto kShopInfo = R"gql(
query ShopInfo { shop { name currencyCode } currentAppInstallation { accessScopes { handle } } }
)gql";

inline constexpr auto kLocations = R"gql(
query Locations($after: String) {
  locations(first: 100, after: $after) { nodes { id name } pageInfo { hasNextPage endCursor } }
}
)gql";

// `name` is deprecated, but its replacement (the catalog's title) needs a second object just for the same text.
inline constexpr auto kChannels = R"gql(
query Channels($after: String) {
  publications(first: 100, after: $after, catalogType: APP) { nodes { id name } pageInfo { hasNextPage endCursor } }
}
)gql";

inline constexpr auto kPublish = R"gql(
mutation Publish($id: ID!, $input: [PublicationInput!]!) {
  publishablePublish(id: $id, input: $input) { userErrors { field message } }
}
)gql";

inline constexpr auto kProductList = R"gql(
query ProductList($query: String, $after: String) {
  products(first: 50, after: $after, query: $query, sortKey: UPDATED_AT, reverse: true) {
    nodes {
      id title handle status vendor
      variantsCount { count }
      featuredMedia { preview { image { url(transform: {maxWidth: 160, maxHeight: 160, preferredContentType: JPG}) } } }
    }
    pageInfo { hasNextPage endCursor }
  }
}
)gql";

inline constexpr auto kProduct = R"gql(
query ProductDetails($id: ID!) {
  product(id: $id) {
    id title handle descriptionHtml vendor productType tags templateSuffix giftCardTemplateSuffix
    isGiftCard requiresSellingPlan combinedListingRole
    seo { title description }
    category { id }
    options { name position linkedMetafield { namespace key } optionValues { name linkedMetafieldValue } }
  }
}
)gql";

inline constexpr auto kProductMedia = R"gql(
query ProductMedia($id: ID!, $after: String) {
  product(id: $id) {
    media(first: 50, after: $after, sortKey: POSITION) {
      nodes { __typename id alt status mediaErrors { message } )gql" GQL_MEDIA_FIELDS R"gql( }
      pageInfo { hasNextPage endCursor }
    }
  }
}
)gql";

inline constexpr auto kProductCollections = R"gql(
query ProductCollections($id: ID!, $after: String) {
  product(id: $id) {
    collections(first: 100, after: $after) {
      nodes { id title handle ruleSet { appliedDisjunctively } }
      pageInfo { hasNextPage endCursor }
    }
  }
}
)gql";

inline constexpr auto kOwnerMetafields = R"gql(
query OwnerMetafields($id: ID!, $after: String) {
  node(id: $id) {
    ... on HasMetafields {
      metafields(first: 100, after: $after) {
        nodes { namespace key type value }
        pageInfo { hasNextPage endCursor }
      }
    }
  }
}
)gql";

inline constexpr auto kProductVariants = R"gql(
query ProductVariants($id: ID!, $after: String) {
  product(id: $id) {
    variants(first: 10, after: $after, sortKey: POSITION) {
      nodes {
        id title position price compareAtPrice sku inventoryPolicy taxable taxCode showUnitPrice requiresComponents
        selectedOptions { name value optionValue { linkedMetafieldValue } }
        barcodes(first: 20) { nodes { value type } }
        unitPriceMeasurement { quantityUnit quantityValue referenceUnit referenceValue }
        media(first: 1) { nodes { id } }
        inventoryItem {
          tracked requiresShipping harmonizedSystemCode countryCodeOfOrigin provinceCodeOfOrigin
          unitCost { amount }
          measurement { weight { unit value } }
          countryHarmonizedSystemCodes(first: 10) { nodes { countryCode harmonizedSystemCode } pageInfo { hasNextPage } }
        }
        metafields(first: 25) { nodes { namespace key type value } pageInfo { hasNextPage } }
      }
      pageInfo { hasNextPage endCursor }
    }
  }
}
)gql";

inline constexpr auto kReference = R"gql(
query Reference($id: ID!) {
  node(id: $id) {
    __typename
    ... on Product { handle }
    ... on ProductVariant { selectedOptions { name value } product { handle } }
    ... on Collection { handle }
    ... on Metaobject { handle type }
    ... on MetaobjectDefinition { type }
    ... on Page { handle }
    ... on Article { handle blog { handle } }
    ... on File { alt }
    ... on GenericFile { url mimeType originalFileSize }
)gql" GQL_MEDIA_FIELDS R"gql(
  }
}
)gql";

inline constexpr auto kFindProduct = R"gql(
query FindProduct($handle: String!) { productByIdentifier(identifier: {handle: $handle}) { id } }
)gql";

inline constexpr auto kFindVariants = R"gql(
query FindVariants($handle: String!, $after: String) {
  productByIdentifier(identifier: {handle: $handle}) {
    variants(first: 100, after: $after) {
      nodes { id selectedOptions { name value } }
      pageInfo { hasNextPage endCursor }
    }
  }
}
)gql";

inline constexpr auto kFindCollection = R"gql(
query FindCollection($handle: String!) {
  collectionByIdentifier(identifier: {handle: $handle}) { id ruleSet { appliedDisjunctively } }
}
)gql";

inline constexpr auto kFindMetaobject = R"gql(
query FindMetaobject($type: String!, $handle: String!) { metaobjectByHandle(handle: {type: $type, handle: $handle}) { id } }
)gql";

inline constexpr auto kFindMetaobjectDefinition = R"gql(
query FindMetaobjectDefinition($type: String!) { metaobjectDefinitionByType(type: $type) { id } }
)gql";

inline constexpr auto kFindPages = R"gql(
query FindPages($query: String!) { pages(first: 50, query: $query) { nodes { id handle } } }
)gql";

inline constexpr auto kFindArticles = R"gql(
query FindArticles($query: String!) { articles(first: 50, query: $query) { nodes { id handle blog { handle } } } }
)gql";

inline constexpr auto kFindFiles = R"gql(
query FindFiles($query: String!) {
  files(first: 25, query: $query) {
    nodes {
      __typename id fileStatus
      ... on GenericFile { url mimeType originalFileSize }
)gql" GQL_MEDIA_FIELDS R"gql(
    }
  }
}
)gql";

inline constexpr auto kFileStatus = R"gql(
query FileStatus($id: ID!) { node(id: $id) { ... on File { fileStatus fileErrors { message } } } }
)gql";

inline constexpr auto kDefinitions = R"gql(
query Definitions($owner: MetafieldOwnerType!, $after: String) {
  metafieldDefinitions(ownerType: $owner, first: 100, after: $after) {
    nodes { namespace key type { name } }
    pageInfo { hasNextPage endCursor }
  }
}
)gql";

inline constexpr auto kDefinition = R"gql(
query Definition($owner: MetafieldOwnerType!, $namespace: String!, $key: String!) {
  metafieldDefinitions(ownerType: $owner, namespace: $namespace, key: $key, first: 1) {
    nodes {
      namespace key name description pinnedPosition
      type { name }
      validations { name value }
      access { storefront customerAccount }
      capabilities {
        adminFilterable { enabled } uniqueValues { enabled } smartCollectionCondition { enabled }
        analyticsQueryable { enabled } cartToOrderCopyable { enabled }
      }
      constraints { key values(first: 250) { nodes { value } pageInfo { hasNextPage } } }
      standardTemplate { namespace key }
    }
  }
}
)gql";

inline constexpr auto kCreateDefinition = R"gql(
mutation CreateDefinition($definition: MetafieldDefinitionInput!) {
  metafieldDefinitionCreate(definition: $definition) { createdDefinition { id } userErrors { field message } }
}
)gql";

inline constexpr auto kEnableStandardDefinition = R"gql(
mutation EnableStandardDefinition($owner: MetafieldOwnerType!, $namespace: String!, $key: String!) {
  standardMetafieldDefinitionEnable(ownerType: $owner, namespace: $namespace, key: $key) {
    createdDefinition { id } userErrors { field message }
  }
}
)gql";

inline constexpr auto kStagedUpload = R"gql(
mutation StagedUpload($input: [StagedUploadInput!]!) {
  stagedUploadsCreate(input: $input) {
    stagedTargets { url resourceUrl parameters { name value } } userErrors { field message }
  }
}
)gql";

inline constexpr auto kCreateFile = R"gql(
mutation CreateFile($files: [FileCreateInput!]!) {
  fileCreate(files: $files) { files { id } userErrors { field message } }
}
)gql";

inline constexpr auto kSetProduct = R"gql(
mutation SetProduct($input: ProductSetInput!, $identifier: ProductSetIdentifiers, $synchronous: Boolean!) {
  productSet(input: $input, identifier: $identifier, synchronous: $synchronous) {
    product { id } productSetOperation { id } userErrors { field message }
  }
}
)gql";

inline constexpr auto kSetProductStatus = R"gql(
query SetProductStatus($id: ID!) {
  productOperation(id: $id) {
    status product { id }
    ... on ProductSetOperation { userErrors { field message } }
  }
}
)gql";

inline constexpr auto kSetMetafield = R"gql(
mutation SetMetafield($metafields: [MetafieldsSetInput!]!) {
  metafieldsSet(metafields: $metafields) { metafields { id } userErrors { field message } }
}
)gql";
