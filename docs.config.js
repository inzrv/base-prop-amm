module.exports = {
  title: 'Base Prop AMM',
  description: 'An experimental proprietary market maker for Base',
  logo: 'img/mark.svg',
  navbar: [
    {type: 'doc', docId: 'getting-started/quick-start', label: 'Quick start', position: 'right'},
    {type: 'doc', docId: 'architecture', label: 'Architecture', position: 'right'},
    {type: 'doc', docId: 'research/experiments', label: 'Experiments', position: 'right'},
  ],
  sidebar: [
    'index',
    {
      type: 'category',
      label: 'Getting started',
      collapsed: false,
      items: [
        'getting-started/quick-start',
        'getting-started/development',
        'getting-started/documentation',
      ],
    },
    {
      type: 'category',
      label: 'How it works',
      collapsed: false,
      items: [
        'architecture',
        'engine/overview',
        {type: 'doc', id: 'engine/architecture', label: 'Event loop'},
        'engine/publication',
        'contracts/fixed-price-pool',
        'contracts/price-feed',
      ],
    },
    {
      type: 'category',
      label: 'Testing',
      collapsed: false,
      items: [
        'testing/overview',
        'testing/anvil-market-maker',
        {type: 'doc', id: 'testing/price-publication', label: 'Delayed inclusion'},
        {type: 'doc', id: 'testing/price-replacement', label: 'Replacement race'},
        'testing/fixed-price-pool',
        'engine/test-support',
        'engine/tls-fixtures',
      ],
    },
    {
      type: 'category',
      label: 'Research',
      collapsed: false,
      items: ['research/experiments', 'research/roadmap'],
    },
  ],
};
